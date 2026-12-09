#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "derby_objects.hpp"
#include "ignite2_objects.hpp"
#include "dremio.hpp"
#include "quesail/redshift_catalog.hpp"
#include "quesail/sundb.hpp"
#include "quesail/oscar.hpp"
#include "quesail/query_context.hpp"
#include "quesail/informix.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "teradata_source.hpp"
#include "exasol_routines.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "olap_routines.hpp"
#include "vertica_routines.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/postgres_materialized_view.hpp"
#include "quesail/cockroach_materialized_view.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/package_members.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/package_design.hpp"
#include "quesail/vendor_routines.hpp"
#include "quesail/standard_routines.hpp"
#include "quesail/databend_routines.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/source_design.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include <QJsonArray>
#include "quesail/view_design.hpp"
#include "quesail/goldendb.hpp"
#include "dolt_catalog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/mysql_trigger_design.hpp"
#include "quesail/table_design.hpp"
#include "table_design_internal.hpp"
#include "quesail/sql.hpp"
#include "quesail/database_sql.hpp"
#include "jdbc_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>
#include <QUuid>
#include <algorithm>
#include <stdexcept>
namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(QString message){throw std::runtime_error(message.toStdString());}
bool mysql(K k){return quesail::isMySqlFamily(k);}
sql::Dialect dialect(K k){return scriptDialect(k);}
QString literal(QString text,K k){if(mysql(k))return text.isEmpty()?"''":"CONVERT(X'"+QString::fromLatin1(text.toUtf8().toHex())+"' USING utf8mb4)";if(quesail::usesPostgresCompatibleSql(k))text.replace("\\","\\\\");text.replace("'","''");return (quesail::usesPostgresCompatibleSql(k)?"E'":k==K::SQLServer?"N'":"'")+text+"'";}
QueryResult checked(Database& db,QString sql,const Cancellation& cancel,QueryLimits limits={}){if(cancel->load())fail("操作已停止");auto result=db.executeDefinition(sql,limits,cancel);if(result.cancelled)fail("操作已停止");if(!result.error.isEmpty())fail(result.error);return result;}
QString qualified(const ConnectionProfile& p,const CatalogNode& n){if(isPackageMember(n))return tableQualifiedName(p,packageMemberBody(n))+"."+quoteIdentifier(n.object,p.driver);return isSourceRelation(n.kind)?viewQualifiedName(p,n):tableQualifiedName(p,n);}

SourceDefinition readOpenGaussMaterializedView(Database& db,const ConnectionProfile& profile,
                                               const CatalogNode& input,const Cancellation& cancel) {
    const auto readBound=[&](QString sql,const QVector<QVariant>& bindings,QueryLimits limits) {
        if (!usesPostgresJdbcBindings(profile.driver)) {
            qsizetype marker=0;
            for (int i=0;i<bindings.size();++i) {
                marker=sql.indexOf('?',marker);
                if (marker<0) fail("物化视图目录参数不完整。");
                const auto parameter="$"+QString::number(i+1);
                sql.replace(marker,1,parameter);
                marker+=parameter.size();
            }
        }
        return db.executeBound(sql,bindings,limits,cancel);
    };
    const auto details=readBound(
        "SELECT current_database(),c.oid::text,pg_get_viewdef(c.oid,true),pg_get_userbyid(c.relowner),"
        "s.spcname,m.ivm,obj_description(c.oid,'pg_class'),c.relacl IS NOT NULL,"
        "c.reloptions IS NOT NULL,EXISTS(SELECT 1 FROM pg_depend d WHERE d.classid='pg_class'::regclass "
        "AND d.objid=c.oid AND d.deptype IN ('e','x')) "
        "FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace JOIN gs_matview m ON m.matviewid=c.oid "
        "JOIN pg_database d ON d.datname=current_database() "
        "JOIN pg_tablespace s ON s.oid=COALESCE(NULLIF(c.reltablespace,0),d.dattablespace) "
        "WHERE c.relkind='m' AND n.nspname=? AND c.relname=?",
        {input.schema,input.object},{2,4194304,1048576});
    if (details.cancelled || cancel->load()) fail("操作已停止");
    if (!details.error.isEmpty()) fail(details.error);
    const auto row=details.rows.value(0);
    const auto database=input.database.isEmpty() ? profile.database : input.database;
    const auto oid=row.value(1).toString();
    if (details.truncated || details.cellTruncated || details.rows.size()!=1 || !oid.toUInt() ||
        (!database.isEmpty() && row.value(0).toString()!=database) ||
        (!input.key.isEmpty() && input.key!=oid) || row.value(2).toString().trimmed().isEmpty())
        fail("无法确认 openGauss 物化视图的完整定义。");
    SourceDefinition result;
    result.node=input;
    result.node.database=row.value(0).toString();
    result.node.key=oid;
    result.exists=true;
    const bool incremental=QStringList{"t","true","1"}.contains(row.value(5).toString());
    const auto owner=row.value(3).toString(),space=row.value(4).toString();
    auto query=row.value(2).toString().trimmed();
    if (query.endsWith(';')) query.chop(1);
    auto& context=result.creationContext;
    context={{"incremental",incremental},{"openGaussMatOid",oid},{"openGaussMatOwner",owner},
             {"openGaussMatSpace",space},{"openGaussMatComment",row.value(6).toString()}};
    const auto columns=readBound(
        "SELECT a.attname,col_description(a.attrelid,a.attnum),"
        "a.attacl IS NOT NULL OR a.attoptions IS NOT NULL OR a.attstattarget>=0 "
        "FROM pg_attribute a WHERE a.attrelid=CAST(? AS oid) AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum",
        {oid},{4096,4194304,16384});
    if (columns.cancelled || cancel->load()) fail("操作已停止");
    if (!columns.error.isEmpty()) fail(columns.error);
    if (columns.truncated || columns.cellTruncated || columns.rows.isEmpty())
        fail("物化视图字段目录读取不完整。");
    bool complex=incremental || owner.isEmpty() || space.isEmpty();
    for (const auto index:{7,8,9}) complex|=QStringList{"t","true","1"}.contains(row.value(index).toString());
    QStringList names;
    QJsonArray columnNotes;
    for (const auto& column:columns.rows) {
        names << quoteIdentifier(column.value(0).toString(),profile.driver);
        if (!column.value(1).isNull())
            columnNotes << QJsonObject{{"name",column.value(0).toString()},{"comment",column.value(1).toString()}};
        complex|=QStringList{"t","true","1"}.contains(column.value(2).toString());
    }
    context["openGaussMatColumns"]=columnNotes;
    const auto name=viewQualifiedName(profile,input);
    result.sql=(incremental ? QString("CREATE INCREMENTAL MATERIALIZED VIEW ") : "CREATE MATERIALIZED VIEW ")+
        name+" ("+names.join(", ")+")"+(space.isEmpty() ? QString{} : " TABLESPACE "+quoteIdentifier(space,profile.driver))+
        " AS\n"+query+';';
    const auto indexes=readBound("SELECT i.relname,pg_get_indexdef(i.oid),obj_description(i.oid,'pg_class'),"
        "x.indisvalid AND x.indisready,COALESCE(s.spcname,''),x.indisclustered "
        "FROM pg_index x JOIN pg_class i ON i.oid=x.indexrelid LEFT JOIN pg_tablespace s ON s.oid=i.reltablespace "
        "WHERE x.indrelid=CAST(? AS oid) ORDER BY i.relname", {oid}, {250,8388608,1048576});
    if (indexes.cancelled || cancel->load()) fail("操作已停止");
    if (!indexes.error.isEmpty()) fail(indexes.error);
    if (indexes.truncated || indexes.cellTruncated) fail("物化视图索引目录读取不完整。");
    QJsonArray definitions;
    for (const auto& index:indexes.rows) {
        if (!QStringList{"t","true","1"}.contains(index.value(3).toString()) || index.value(1).toString().isEmpty())
            complex=true;
        definitions << QJsonObject{{"name",index.value(0).toString()},{"definition",index.value(1).toString()},
            {"comment",index.value(2).toString()},{"space",index.value(4).toString()},
            {"clustered",QStringList{"t","true","1"}.contains(index.value(5).toString())}};
    }
    context["openGaussMatIndexes"]=definitions;
    if (!complex) {
        const auto scannable=db.execute("SELECT 1 FROM "+name+" LIMIT 0",{1,8192,1024},cancel);
        if (scannable.cancelled || cancel->load()) fail("操作已停止");
        complex=!scannable.error.isEmpty();
    }
    if (complex) {
        context["readOnlyDefinition"]=true;
        context["readOnlyReason"]="此物化视图使用增量刷新、专用存储、特殊授权或不可读取状态。请使用 openGauss 原生命令迁移。";
    }
    return result;
}

SourceDesignResult replaceOpenGaussMaterializedView(Database& db,const ConnectionProfile& profile,
    const SourceDefinition& before,const CatalogNode& target,const QString& statement,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    bool transaction=false,committing=false;
    const auto txn=[&](TransactionAction operation,const Cancellation& token) {
        if (hasGaussDatabaseNode(profile.driver)) return gaussTransaction(db,operation,token);
        const auto status=db.transaction(operation,token);
        if (status.cancelled || token->load()) fail("操作已停止");
        if (!status.error.isEmpty()) fail(status.error);
    };
    try {
        if (before.creationContext.value("readOnlyDefinition").toBool() ||
            isSystemCatalogNode(profile.driver,target)) fail("请选择可编辑的普通物化视图。");
        const auto name=viewQualifiedName(profile,target);
        const auto owner=before.creationContext.value("openGaussMatOwner").toString();
        const auto apply=[&](const QString& sql){checked(db,sql,cancel);};
        txn(TransactionAction::Begin,cancel);
        transaction=true;
        apply("SET LOCAL lockwait_timeout = 5000");
        apply("ALTER MATERIALIZED VIEW "+name+" OWNER TO "+quoteIdentifier(owner,profile.driver));
        const auto fresh=readOpenGaussMaterializedView(db,profile,before.node,cancel);
        if (fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)
            fail("物化视图已变化，请重新读取。");
        apply("SET LOCAL ROLE "+quoteIdentifier(owner,profile.driver));
        apply("DROP MATERIALIZED VIEW "+name+" RESTRICT");
        apply(statement);
        const auto old=before.creationContext;
        const auto indexes=old.value("openGaussMatIndexes").toArray();
        for (const auto& item:indexes) {
            const auto index=item.toObject();
            const auto indexName=quoteIdentifier(index.value("name").toString(),profile.driver);
            const auto full=quoteIdentifier(target.schema,profile.driver)+'.'+indexName;
            apply(index.value("definition").toString());
            const auto space=index.value("space").toString();
            if (!space.isEmpty()) apply("ALTER INDEX "+full+" SET TABLESPACE "+quoteIdentifier(space,profile.driver));
            const auto comment=index.value("comment").toString();
            if (!comment.isEmpty()) apply("COMMENT ON INDEX "+full+" IS "+literal(comment,profile.driver));
            if (index.value("clustered").toBool()) apply("ALTER TABLE "+name+" CLUSTER ON "+indexName);
        }
        const auto comment=old.value("openGaussMatComment").toString();
        if (!comment.isEmpty()) apply("COMMENT ON MATERIALIZED VIEW "+name+" IS "+literal(comment,profile.driver));
        for (const auto& item:old.value("openGaussMatColumns").toArray()) {
            const auto column=item.toObject();
            apply("COMMENT ON COLUMN "+name+'.'+quoteIdentifier(column.value("name").toString(),profile.driver)+
                " IS "+literal(column.value("comment").toString(),profile.driver));
        }
        auto created=target;
        created.key.clear();
        const auto verified=readOpenGaussMaterializedView(db,profile,created,cancel);
        for (const auto* key:{"incremental","openGaussMatOwner","openGaussMatSpace","openGaussMatComment",
                             "openGaussMatColumns","openGaussMatIndexes"})
            if (verified.creationContext.value(key)!=old.value(key)) fail("物化视图元数据未能完整保留。");
        committing=true;
        txn(TransactionAction::Commit,cancel);
        transaction=false;
        result.applied=true;
        result.definition=verified;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        if (transaction) {
            try { txn(TransactionAction::Rollback,cancellation()); result.rolledBack=!committing; } catch (...) {}
            result.partial=!result.rolledBack;
        }
    }
    return result;
}

SourceDefinition readOracleMaterializedView(Database& db, const ConnectionProfile& profile,
                                            const CatalogNode& node, const Cancellation& cancel) {
    const bool golden = profile.driver == K::GoldenDb;
    const auto owner = golden ? node.database : node.schema;
    if (owner.isEmpty() || node.object.isEmpty()) fail("请选择带有完整名称的物化视图");
    if (golden) verifyGoldenDbMaterializedView(db,node,cancel);
    constexpr QueryLimits limits{2, 4 * 1024 * 1024, 1024 * 1024};
    const auto read = [&](const QString& sql) {
        if (cancel->load()) fail("操作已停止");
        const auto result = db.executeBound(sql, {node.object, owner}, limits, cancel);
        if (result.cancelled || cancel->load()) fail("操作已停止");
        if (!result.error.isEmpty()) fail(result.error);
        if (result.truncated || result.cellTruncated || result.rows.size() != 1)
            fail("服务器未返回一份完整的物化视图定义");
        const auto source = result.rows.front().value(0).toString().trimmed();
        if (source.isEmpty()) fail("服务器未返回物化视图定义");
        return source;
    };
    const bool oceanBase = profile.driver == K::OceanBaseOracle;
    SourceDefinition result;
    result.node = node;
    result.exists = true;
    try {
        result.sql = read(golden
            ? "SELECT DBMS_METADATA.GET_DDL('MATERIALIZED_VIEW', ?, ?) FROM dual"
            : oceanBase ? "SELECT SYS.DBMS_METADATA.GET_DDL('MATERIALIZED_VIEW', ?, ?) FROM dual"
            : "SELECT SYS.DBMS_METADATA.GET_DDL('MATERIALIZED_VIEW', :1, :2) FROM dual");
    } catch (const std::exception& error) {
        if (cancel->load()) throw;
        const auto metadataError = QString::fromUtf8(error.what());
        result.sql = read(golden
            ? "SELECT query FROM all_mviews WHERE mview_name=? AND owner=?"
            : oceanBase ? "SELECT query FROM sys.all_mviews WHERE mview_name=? AND owner=?"
            : "SELECT query FROM all_mviews WHERE mview_name=:1 AND owner=:2");
        result.creationContext["queryOnly"] = true;
        result.creationContext["definitionNotice"] = "当前只读取到查询正文。完整定义需要对象所有者或具有目录权限的账号。\n" + metadataError;
    }
    return result;
}

sql::StatementSpan definitionSpan(const QByteArray& bytes,K kind){
    const std::string_view source(bytes.constData(),bytes.size());
    if(mysql(kind)){
        const auto parsed=sql::lex(source,sql::Dialect::MySQL);
        const auto first=std::find_if(parsed.tokens.begin(),parsed.tokens.end(),
            [](const auto& token){return token.kind!=sql::TokenKind::Comment;});
        if(first!=parsed.tokens.end() && first->kind==sql::TokenKind::Word &&
           bytes.mid(first->begin,first->end-first->begin).compare("DELIMITER",Qt::CaseInsensitive)==0){
            const auto statements=sql::splitStatements(source,sql::Dialect::MySQL);
            if(statements.size()!=1)fail("对象编辑器一次只保存一个 CREATE 定义，请移除脚本中的其他 SQL");
            return statements.front();
        }
    }
    return {0,source.size(),false};
}
struct Target {QString kind,name,schema,database;int begin=0,end=0;bool ifNotExists=false;};
Target target(const QByteArray& bytes,K kind){auto parsed=sql::lex(bytes.toStdString(),dialect(kind));if(!parsed.diagnostics.empty())fail(QString::fromStdString(parsed.diagnostics.front().message));QVector<sql::Token> tokens;for(auto token:parsed.tokens)if(token.kind!=sql::TokenKind::Comment)tokens<<token;if(tokens.isEmpty())fail("请输入对象定义");auto word=[&](int i){return QString::fromUtf8(bytes.mid(tokens[i].begin,tokens[i].end-tokens[i].begin));};auto first=word(0).toUpper();if(first!="CREATE" && !((kind==K::SQLServer || kind==K::Phoenix) && first=="ALTER"))fail("对象编辑器需要完整的 CREATE 定义");
    int index=-1;Target out;for(int i=1;i<qMin(80,int(tokens.size()));++i){if(tokens[i].kind!=sql::TokenKind::Word)continue;auto w=word(i).toUpper();if(QStringList{"TABLE","INDEX","DATABASE","SCHEMA"}.contains(w))fail("对象定义类型不匹配");if(w=="FUNCTION" || w=="PROCEDURE" || w=="VIEW" || w=="TRIGGER" || (kind==K::SQLServer && w=="PROC")){
        if(w=="VIEW")for(int j=1;j<i;++j)if(QStringList{"LIVE","WINDOW","TEMPORARY","TEMP"}.contains(word(j).toUpper()))fail("普通视图编辑器不支持临时或特殊视图");
        out.kind=w=="VIEW" && (usesStandardMySqlDialect(kind) ? isMySqlMaterializedViewDefinition(QString::fromUtf8(bytes)) :
            i>0 && word(i-1).compare("MATERIALIZED",Qt::CaseInsensitive)==0)
            ? QString("materializedView") : w=="PROC" ? QString("procedure") : w.toLower();
        index=i+1;break;}}
    if(index<0 || index>=tokens.size())fail("未找到视图、函数、存储过程或触发器名称");if(index+2<tokens.size() && word(index).compare("IF",Qt::CaseInsensitive)==0 && word(index+1).compare("NOT",Qt::CaseInsensitive)==0 && word(index+2).compare("EXISTS",Qt::CaseInsensitive)==0){out.ifNotExists=true;index+=3;}
    auto name=[&](int i){if(i>=tokens.size())fail("对象名称不完整");auto token=tokens[i];auto value=word(i);if(token.kind==sql::TokenKind::Identifier || ((kind==K::GreatSql || kind==K::GoldenDb) && token.kind==sql::TokenKind::String && value.startsWith('"'))){if (value.startsWith("U&\"", Qt::CaseInsensitive)) return decodeIvorySqlIdentifier(value);
    auto quote=value.left(1);value=value.mid(1,value.size()-2);if (kind == K::ClickHouse && quote == "`") {
        QString identifier;
        for (qsizetype j = 0; j < value.size(); ++j) {
            const auto ch = value.at(j);
            if (ch == '\\') {
                if (++j == value.size() || (value.at(j) != '\\' && value.at(j) != '`'))
                    fail("无法识别 ClickHouse 对象名称中的转义");
                identifier += value.at(j);
            } else {
                if (ch == '`' && j + 1 < value.size() && value.at(j + 1) == '`') ++j;
                identifier += ch;
            }
        }
        return identifier;
    }
    value.replace(quote=="["?"]]":quote+quote,quote=="["?"]":quote);return value;}if(token.kind!=sql::TokenKind::Word)fail("对象名称无效");return (quesail::usesPostgresCompatibleSql(kind) || kind==K::Redshift)?value.toLower():(kind==K::SunDb || kind==K::Oscar || kind==K::XuguDb || usesOracleSql(kind) || usesSchemaOnlyJdbc(kind) || isH2Family(kind) || kind==K::HsqlDb || kind==K::Derby || kind==K::Db2 || kind==K::Firebird || kind==K::Snowflake || kind==K::Phoenix || kind==K::Ignite2)?value.toUpper():value;};
    if (kind==K::Dremio) {
        out.begin=tokens[index].begin;
        QStringList parts{name(index)};
        while (index+1<tokens.size() && word(index+1)==".") {
            index+=2;
            parts<<name(index);
        }
        out.end=tokens[index].end;
        out.name=parts.takeLast();
        out.schema=dremioQualifiedPath(parts);
        return out;
    }
    out.begin=tokens[index].begin;out.name=name(index);out.end=tokens[index].end;if(index+2<tokens.size() && word(index+1)=="."){out.schema=out.name;out.name=name(index+2);out.end=tokens[index+2].end;if(index+3<tokens.size() && word(index+3)=="."){if(!isTrinoFamily(kind) && kind!=K::BigQuery && kind!=K::DuckDb && kind!=K::Snowflake && kind!=K::DatabricksSql && !usesSparkObjectDialect(kind))fail("请使用当前数据库中的 Schema / 对象名称");if(index+4>=tokens.size())fail("对象名称不完整");out.database=out.schema;out.schema=out.name;out.name=name(index+4);out.end=tokens[index+4].end;if(index+5<tokens.size() && word(index+5)==".")fail("对象名称层级过多");}}
    if (kind==K::BigQuery && out.schema.isEmpty() && out.name.contains('.')) {
        const auto parts=out.name.split('.');
        if (parts.size()<2 || parts.size()>3 || parts.contains(QString{})) fail("BigQuery 对象名称层级无效。");
        out.name=parts.last();
        out.schema=parts[parts.size()-2];
        if (parts.size()==3) out.database=parts.front();
    }
    if (kind==K::ArgoDb && out.kind=="view") {
        int depth=0;
        for (int i=index+1;i+1<tokens.size();++i) {
            if (tokens[i].begin<static_cast<std::size_t>(out.end)) continue;
            const auto current=word(i).toUpper();
            if (current=="(") ++depth;
            else if (current==")") --depth;
            else if (!depth && current=="AS") break;
            else if (!depth && current=="WITH" && word(i+1).compare("MATERIALIZED",Qt::CaseInsensitive)==0) {
                out.kind="materializedView";
                break;
            }
        }
    }
    return out;
}
QString createMode(QString sql,K k,bool replace,bool forceAlter=false){auto bytes=sql.toUtf8();auto parsed=sql::lex(bytes.toStdString(),dialect(k));QVector<sql::Token> tokens;for(auto t:parsed.tokens)if(t.kind!=sql::TokenKind::Comment)tokens<<t;if(tokens.size()<2)fail("对象定义不完整");auto word=[&](int i){return QString::fromUtf8(bytes.mid(tokens[i].begin,tokens[i].end-tokens[i].begin)).toUpper();};int end=tokens[0].end;if(word(0)=="ALTER")bytes.replace(tokens[0].begin,tokens[0].end-tokens[0].begin,"CREATE");else if(tokens.size()>2 && word(1)=="OR" && (word(2)=="REPLACE" || word(2)=="ALTER")){end=tokens[2].end;bytes.remove(tokens[0].end,end-tokens[0].end);}
    if(replace){if(k==K::Teradata)bytes.replace(tokens[0].begin,6,"REPLACE");else if(k==K::SQLServer || k==K::Firebird || forceAlter)bytes.replace(tokens[0].begin,6,"ALTER");else bytes.insert(tokens[0].begin+6," OR REPLACE");}return QString::fromUtf8(bytes);
}
QString databricksViewAlterSql(const ConnectionProfile& profile,const CatalogNode& node,
                              const QString& statement,const QString& baseline) {
    const auto parts=[&](const QString& text) {
        const auto bytes=text.toUtf8();
        const auto object=target(bytes,profile.driver);
        const auto tokens=sql::lex(bytes.toStdString(),dialect(profile.driver)).tokens;
        int depth=0;
        for (const auto& token:tokens) {
            if (token.begin<static_cast<std::size_t>(object.end)) continue;
            const auto word=bytes.mid(token.begin,token.end-token.begin).toUpper();
            if (word=="(") ++depth;
            else if (word==")") --depth;
            else if (!depth && word=="AS") {
                return qMakePair(QString::fromUtf8(bytes.mid(object.end,token.begin-object.end)).simplified(),
                    QString::fromUtf8(bytes.mid(token.end)).trimmed());
            }
        }
        fail("未找到 Databricks 视图查询正文。");
    };
    const auto old=parts(baseline);
    const auto next=parts(statement);
    if (old.first!=next.first) fail("保留视图声明的选项，修改 AS 后面的查询。");
    if (next.second.isEmpty()) fail("视图查询不能为空。");
    return "ALTER VIEW "+databricksQualifiedName(profile,node)+" AS "+next.second;
}

QString snowflakeReplaceView(const QString& statement,const QString& previous,K kind) {
    if (previous.contains("#UNKNOWN_POLICY",Qt::CaseInsensitive) ||
        previous.contains("#UNKNOWN_TAG",Qt::CaseInsensitive))
        fail("当前角色看不到完整的策略或标签，无法安全保存。");
    auto bytes=statement.toUtf8();
    const auto identity=target(bytes,kind);
    const auto lexed=sql::lex(bytes.toStdString(),dialect(kind));
    QVector<sql::Token> tokens;
    for (auto token:lexed.tokens)
        if (token.begin>=size_t(identity.end) && token.kind!=sql::TokenKind::Comment) tokens<<token;
    const auto word=[&](int position) {
        if (position>=tokens.size()) return QByteArray{};
        const auto token=tokens[position];
        return bytes.mid(token.begin,token.end-token.begin).toUpper();
    };
    int offset=identity.kind=="materializedView" ? identity.end : -1;
    int depth=0;
    for (int i=0;i<tokens.size();++i) {
        const auto current=word(i);
        if (current=="(") ++depth;
        if (current==")") --depth;
        if (depth!=0 || tokens[i].kind!=sql::TokenKind::Word) continue;
        if (current=="COPY" && word(i+1)=="GRANTS") return statement;
        if (current=="COPY" && word(i+1)=="=") {
            for (int j=i+3;j<tokens.size() && word(j)!=")";++j)
                if (word(j)=="GRANTS") return statement;
            fail("请在 COPY 选项中加入 GRANTS，以保留现有授权。");
        }
        if (offset<0 && (current=="COMMENT" || current=="AGGREGATION" || current=="JOIN" ||
            current=="COPY" || current=="AS" || (current=="WITH" &&
                 (word(i+1)=="CONTACT" || word(i+1)=="AGGREGATION" || word(i+1)=="JOIN"))))
            offset=tokens[i].begin;
        if (current=="AS") break;
    }
    if (offset<0) fail("未找到 Snowflake 视图查询正文。");
    bytes.insert(offset," COPY GRANTS ");
    return QString::fromUtf8(bytes);
}
QStringList pgOids(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& cancel) {
    const PostgresCatalogNames names(p.driver);
    const auto result=checked(db,"SELECT p.oid::text FROM "+names.object("proc")+" p JOIN "+names.object("namespace")+
        " s ON s.oid=p.pronamespace WHERE s.nspname="+literal(n.schema,p.driver)+" AND p.proname="+
        literal(n.object,p.driver)+postgresRoutineKindFilter(p.driver,n.kind=="procedure")+
        " ORDER BY p.oid",cancel,{10000,1024*1024,1024});
    if (result.truncated || result.cellTruncated) fail("例程重载目录超过完整读取上限");
    QStringList out;
    for (const auto& row:result.rows) out<<row.value(0).toString();
    return out;
}
QStringList pgParameterDeclarations(const QString& source) {
    const auto bytes=source.toUtf8();const auto identity=target(bytes,K::PostgreSQL);
    const auto parsed=sql::lex(bytes.toStdString(),sql::Dialect::PostgreSQL);
    QStringList declarations;int depth=0,bracketDepth=0;bool defaultValue=false;
    for(const auto& token:parsed.tokens) {
        if(token.begin<size_t(identity.end) || token.kind==sql::TokenKind::Comment)continue;
        auto value=QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin));
        if(!depth && value!="(")fail("例程参数声明不完整");
        if(value=="(")++depth;
        if(value==")" && --depth==0)return declarations;
        if(value=="[")++bracketDepth;
        if(value=="]")--bracketDepth;
        if(depth==1 && !bracketDepth) {
            if(value=="=" || (token.kind==sql::TokenKind::Word && value.compare("DEFAULT",Qt::CaseInsensitive)==0)){defaultValue=true;continue;}
            if(value==",")defaultValue=false;
        }
        if(!defaultValue)declarations<< (token.kind==sql::TokenKind::Word?value.toLower():value);
    }
    fail("例程参数声明不完整");
}
QString oracleCompilationNotice(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel) {
    const auto predicate=" WHERE owner="+literal(node.schema,p.driver)+" AND ";
    const auto type=node.kind=="materializedView"?QString("MATERIALIZED VIEW"):node.kind.toUpper();
    if(usesSchemaOnlyJdbc(p.driver)) {
        const auto typeFilter = p.driver == K::YashanDb && node.kind == "function" ?
            QString(" IN ('FUNCTION','UDF')") : "=" + literal(type,p.driver);
        const auto status=checked(db,"SELECT status FROM all_objects"+predicate+"object_name="+literal(node.object,p.driver)+
            " AND object_type"+typeFilter,cancel,{2,4096,1024});
        return status.rows.size()==1 && status.rows[0][0].toString()=="VALID"?QString{}:QString("服务器报告对象处于无效状态，请检查定义并重新编译。");
    }
    const auto errors=checked(db,"SELECT line,position,text FROM all_errors"+predicate+"name="+literal(node.object,p.driver)+" AND type="+literal(type,p.driver)+" ORDER BY sequence",cancel,{10000,4*1024*1024,65536});
    QString notice;for(const auto& row:errors.rows)notice+=QString("%1:%2 %3\n").arg(row[0].toString(),row[1].toString(),row[2].toString());
    if(errors.truncated || errors.cellTruncated)notice+="编译信息超过显示上限。";
    return notice;
}
QStringList mysqlGrants(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& cancel,bool gbase=false) {
    // CONVERT(X'…' USING utf8mb4) and the system privilege columns can have
    // different implicit collations (notably OceanBase). Compare bytes after
    // folding routine names, whose privilege keys are case insensitive.
    const auto bytes=[](QString value){return "CAST("+value+" AS BINARY)";};
    const auto scope = n.database.isEmpty() ? p.database : n.database;
    const auto database = literal(p.driver == K::Dolt ? scope.section('/',0,0) : scope,p.driver);
    const auto name=literal(n.object,p.driver),type=literal(n.kind.toUpper(),p.driver);
    const auto result=checked(db,QString("SELECT Host,User,Proc_priv FROM ")+(gbase?"gbase":"mysql")+".procs_priv WHERE "+
        bytes("Db")+"="+bytes(database)+" AND "+bytes("LOWER(Routine_name)")+"="+bytes("LOWER("+name+")")+
        " AND "+bytes("UPPER(Routine_type)")+"="+bytes(type),cancel,{10000,4*1024*1024,4096});
    if(result.truncated || result.cellTruncated)fail("例程授权超过完整读取上限，已取消重建");
    QStringList statements;
    for(const auto& row:result.rows) {
        QStringList privileges;bool grant=false;
        for(const auto& value:row[2].toString().split(',')) {
            if(value.compare("Execute",Qt::CaseInsensitive)==0)privileges<<"EXECUTE";
            else if(value.compare("Alter Routine",Qt::CaseInsensitive)==0)privileges<<"ALTER ROUTINE";
            else if(value.compare("Grant",Qt::CaseInsensitive)==0)grant=true;
            else fail("例程含无法完整保留的授权，请使用 SQL 管理");
        }
        if(privileges.isEmpty())continue;
        statements<<"GRANT "+privileges.join(", ")+" ON "+n.kind.toUpper()+" "+qualified(p,n)+" TO "+
            quoteIdentifier(row[1].toString(),p.driver)+"@"+quoteIdentifier(row[0].toString(),p.driver)+
            (grant?" WITH GRANT OPTION":"");
    }
    return statements;
}
}
bool supportsSourceDesign(K kind,const QString& object){
    if (kind==K::Materialize) return materializeSourceKind(object);
    if (kind==K::RisingWave) return isSourceRelation(object) || object=="function" || object=="streamSource" || object=="streamSink";
    if ((usesInformixObjectCatalog(kind) && object=="trigger") || (kind==K::GBase8s && object=="materializedView")) return true;
    if (kind==K::KwDb) return isSourceRelation(object) || isRoutineObject(object) || object=="trigger";
    if (kind==K::QuestDb) return isSourceRelation(object);
    if (kind==K::Tdengine) return object=="view" || object=="function" || object=="tdRsma";
    if (kind==K::IoTDb) return object=="view" || object=="function" || object=="trigger";
    if(isPackageObject(object))return supportsPackages(kind);
    if (kind==K::Phoenix && object=="function") return true;
    if(isRoutineObject(object))return supportsRoutineDesign(kind,object);
    if(object=="sequence")return supportsSequences(kind);
    if (object=="trigger") return kind==K::Teradata || (routineSqlKind(kind)==K::MySQL && kind!=K::PolarDbX && kind!=K::TdSql && kind!=K::GBase8a) || kind==K::MariaDB || kind==K::PolarDbMySql || kind==K::PolarDbXStandard || kind==K::GreatSql || kind==K::OceanBase || kind==K::Dolt || supportsCrossDatabaseTriggers(kind);
    if (object=="materializedView") return kind==K::GBase8a || kind==K::H2 || isTrinoFamily(kind) || kind==K::Redshift || kind==K::Oscar || kind==K::BigQuery || kind==K::Databend || hasOlapWorkbench(kind) || (usesNativePostgres(kind) && kind!=K::Doltgres) || usesPostgresJdbcBindings(kind) || usesOracleSql(kind) || usesSchemaOnlyJdbc(kind) || kind==K::ClickHouse || usesStandardMySqlDialect(kind) || kind==K::OceanBase || kind==K::PolarDbMySql || kind==K::PolarDbX || kind==K::GreatSql || kind==K::GoldenDb || kind==K::Snowflake || kind==K::DatabricksSql || kind==K::Hive || usesTranswarpWarehouse(kind);
    if (object=="view") return supportsViewDesign(kind);
    if (kind==K::SQLite) return false;
    return (object=="view" || isRoutineObject(object)) &&
        (mysql(kind) || kind==K::PostgreSQL || kind==K::PolarDbPostgres ||
         usesOracleSql(kind) || kind==K::SQLServer);
}
bool supportsSourceDesign(K kind,const CatalogNode& node) {
    if (isGenericJdbc(kind)) return genericJdbcViewDialect(node)!=K::Unknown ||
        (genericJdbcPostgresObject(node) && (isRoutineObject(node.kind) || node.kind=="trigger"));
    return supportsSourceDesign(kind,node.kind);
}

SourceDefinition materializedViewRevisionDraft(const ConnectionProfile& profile,
                                               const SourceDefinition& original, const QString& newName) {
    const auto& prior=original.node;
    const bool gbase=profile.driver==K::GBase8a;
    if (!supportsMaterializedViewRevision(profile.driver) || !original.exists ||
        prior.kind!="materializedView" || prior.object.isEmpty() ||
        (gbase ? prior.database.isEmpty() || !prior.tableProperties.contains("gbaseMaterializedClusterId") : prior.schema.isEmpty()) ||
        (profile.driver==K::PrestoSql && prior.database.isEmpty()) ||
        isSystemCatalogNode(profile.driver,prior) || profile.readOnly || profile.http.enabled)
        fail("请选择可写连接中的已保存物化视图。");
    if (profile.driver==K::H2 && original.creationContext.contains("h2MaterializedRevisionAvailable") &&
        !original.creationContext.value("h2MaterializedRevisionAvailable").toBool())
        fail("另存物化视图需要 H2 2.5.252 或更新版本的命名内存数据库。");
    if (profile.driver==K::Oscar && !original.creationContext.value("oscarMaterializedRevisionAvailable").toBool())
        fail(original.creationContext.value("readOnlyReason").toString());
    if (newName.trimmed()!=newName || newName.isEmpty() || newName.toUtf8().size()>(gbase?64:128) ||
        newName.compare(prior.object,Qt::CaseInsensitive)==0 ||
        std::any_of(newName.cbegin(),newName.cend(),[](QChar character) { return character.unicode()<32; }) ||
        (profile.driver==K::PrestoSql && isPrestoSqlMaterializedStorage(newName)))
        fail("请输入和原对象不同的有效视图名称。");

    const auto bytes=original.sql.toUtf8();
    if (bytes.size()>4*1024*1024 || original.sql.contains(QChar::Null))
        fail("原定义超出另存限制。");
    std::string error;
    if (!sql::isSingleStatement(bytes.toStdString(),dialect(profile.driver),error))
        fail(QString::fromStdString(error));
    const auto parsed=target(bytes,profile.driver);
    const auto matches=[&](const QString& found,const QString& expected) {
        return found.compare(expected,profile.driver==K::PrestoSql ? Qt::CaseInsensitive : Qt::CaseSensitive)==0;
    };
    if (parsed.kind!=prior.kind || !matches(parsed.name,prior.object) ||
        (!parsed.schema.isEmpty() && !matches(parsed.schema,gbase ? prior.database : prior.schema)) ||
        (!parsed.database.isEmpty() && !matches(parsed.database,prior.database)))
        fail("原定义的对象与选中的物化视图不同，请重新读取。");

    SourceDefinition draft;
    draft.node.kind=prior.kind;
    draft.node.object=draft.node.name=profile.driver==K::PrestoSql ? newName.toLower() : newName;
    draft.node.database=prior.database;
    draft.node.schema=prior.schema;
    if (gbase)
        draft.node.tableProperties["gbaseMaterializedClusterId"]=prior.tableProperties.value("gbaseMaterializedClusterId");
    draft.sql=createMode(rewriteSourceTarget(original.sql,profile,draft.node),profile.driver,false);
    draft.creationContext["editorHint"]=profile.driver==K::PrestoSql
        ? "保存时会按新名称创建物化视图。存储属性请核对 WITH 子句，新视图的权限由服务端创建规则决定。"
        : "保存时会按新名称创建物化视图，使用新查询重新生成数据。";
    return draft;
}
QString sourceTemplate(const ConnectionProfile& original,const CatalogNode& n){
    if (original.driver==K::GBase8a && n.kind=="materializedView")
        return gbaseMaterializedViewTemplate(original,n);
    if (isGenericJdbc(original.driver)) {
        auto syntax=original;
        syntax.driver=genericJdbcPostgresObject(n) ? K::PostgreSQL : genericJdbcViewDialect(n);
        if (syntax.driver==K::Unknown) fail("此 JDBC 对象不支持定义编辑。");
        return sourceTemplate(syntax,n);
    }
    if (original.driver==K::Materialize) return materializeSourceTemplate(n);
    if (original.driver==K::RisingWave) return risingWaveSourceTemplate(n);
    if ((usesInformixObjectCatalog(original.driver) && (n.kind=="view" || n.kind=="trigger")) ||
        (original.driver==K::GBase8s && n.kind=="materializedView"))
        return informixSourceTemplate(original,n);
    if (original.driver==K::KwDb) return kwdbSourceTemplate(n);
    if (original.driver==K::QuestDb && isSourceRelation(n.kind)) return questDbViewTemplate(n);
    if (original.driver==K::Tdengine) return tdengineSourceTemplate(n);
    if (original.driver==K::IoTDb) return iotdbSourceTemplate(original,n);
    if (original.driver==K::Teradata && n.kind=="trigger") return teradataSourceTemplate(n);
    if (original.driver==K::TimescaleDb && n.kind=="materializedView" &&
        n.tableProperties.value("timescaleContinuous").toBool())
        return timescaleContinuousTemplate(n);
    if(isPackageObject(n.kind))return packageTemplate(original,n);
    if((isRoutineObject(n.kind) || n.kind=="trigger") && !supportsSourceDesign(original.driver,n.kind))fail("此数据库不支持此对象的定义编辑");
    if(isRoutineObject(n.kind) && hasSpecializedRoutineDesign(original.driver))return routineTemplate(original,n);
    auto p=original;if(isRoutineObject(n.kind) || (n.kind=="trigger" && routineSqlKind(p.driver)==K::MySQL))p.driver=routineSqlKind(p.driver);if(n.kind=="view")p.driver=viewSqlKind(p.driver);
if(n.kind=="sequence")return sequenceTemplate(p,n);auto name=qualified(p,n);
    if (p.driver==K::Dremio && n.kind=="function")
        return "CREATE FUNCTION "+name+"(x INT) RETURNS INT RETURN x;";
    if (p.driver==K::Phoenix && n.kind=="function")
        return "CREATE FUNCTION "+quoteIdentifier(n.object,p.driver)+"(VARCHAR) RETURNS VARCHAR\n"
            "AS 'com.example.PhoenixFunction';";
    if (p.driver==K::Derby && n.kind=="view") return "CREATE VIEW "+name+" (VALUE_ID) AS\nVALUES 1;";
    if (p.driver==K::Ignite2 && n.kind=="view") return "CREATE VIEW "+name+" AS\nSELECT 1 AS VALUE_ID;";
    if (p.driver==K::Phoenix && n.kind=="view")
        return "CREATE VIEW "+name+" AS\nSELECT * FROM "+
            (n.schema.isEmpty()?QString{}:quoteIdentifier(n.schema,p.driver)+".")+quoteIdentifier("BASE_TABLE",p.driver)+";";
    if (p.driver==K::SapHana && n.kind=="view") return "CREATE VIEW "+name+" AS\nSELECT 1 AS value FROM DUMMY;";
    if (isSpanner(p.driver) && n.kind=="view")
        return "CREATE VIEW "+spannerObjectName(p,n)+" SQL SECURITY INVOKER AS\nSELECT 1 AS value;";
    if (n.kind == "materializedView" && (usesStandardMySqlDialect(p.driver) || p.driver == K::OceanBase || p.driver == K::PolarDbMySql))
        return "CREATE MATERIALIZED VIEW " + name +
            (!usesStandardMySqlDialect(p.driver) ? " REFRESH COMPLETE ON DEMAND" : "") +
            " AS\nSELECT id FROM source_table;";
    if (n.kind == "materializedView" && p.driver == K::GreatSql)
        return "CREATE MATERIALIZED VIEW " + name + "\nBUILD IMMEDIATE REFRESH COMPLETE ON DEMAND\nAS\nSELECT id FROM " +
            quoteIdentifier(n.database.isEmpty() ? p.database : n.database,p.driver) + ".`table_name`;";
    if (n.kind=="materializedView" && (p.driver==K::Hive || usesTranswarpWarehouse(p.driver))) {
        auto source=n;
        source.kind="table";
        source.object="source_table";
        if (p.driver==K::ArgoDb)
            return "CREATE VIEW "+name+" WITH MATERIALIZED AS\nSELECT id FROM "+qualified(p,source)+";";
        return "CREATE MATERIALIZED VIEW "+name+" STORED AS ORC AS\nSELECT id FROM "+qualified(p,source)+";";
    }
    if (n.kind=="materializedView" && p.driver==K::Oscar)
        return "CREATE MATERIALIZED VIEW "+name+" AS\nSELECT id FROM "+quoteIdentifier(n.schema,p.driver)+
            "."+quoteIdentifier("SOURCE_TABLE",p.driver)+";";
    if (n.kind=="materializedView" && p.driver==K::Snowflake) {
        auto source=n;
        source.kind="table";
        source.object="SOURCE_TABLE";
        return "CREATE MATERIALIZED VIEW "+name+" AS\nSELECT * FROM "+qualified(p,source)+";";
    }
    if (n.kind=="materializedView" && hasOlapWorkbench(p.driver)) {
        const auto option=p.driver==K::StarRocks?QString("REFRESH ASYNC"):QString("BUILD DEFERRED REFRESH AUTO ON MANUAL");
        return "CREATE MATERIALIZED VIEW "+name+"\n"+option+"\nDISTRIBUTED BY HASH (id)\nAS\nSELECT id FROM source_table;";
    }
    if (n.kind=="materializedView" && p.driver==K::Databend)
        return "CREATE MATERIALIZED VIEW "+name+" AS\nSELECT * FROM "+quoteIdentifier(n.database,p.driver)+".source_table;";
    if (n.kind == "materializedView" && p.driver == K::ClickHouse)
        return "CREATE MATERIALIZED VIEW " + name +
            "\nENGINE = MergeTree ORDER BY id\nAS\nSELECT 1 AS id;";
    if(n.kind=="trigger" && supportsCrossDatabaseTriggers(p.driver))return triggerTemplate(p,n);
    if(n.kind=="trigger"){auto table=n;table.object=n.key.isEmpty()?QString("table_name"):n.key;return "CREATE TRIGGER "+name+"\nBEFORE INSERT ON "+qualified(p,table)+"\nFOR EACH ROW\nBEGIN\n    -- 在这里编写触发器逻辑，可使用 NEW.字段名 / OLD.字段名\n    SET @quesail_trigger_seen = 1;\nEND";}if(isSourceRelation(n.kind))return QString(n.kind=="view"?"CREATE VIEW ":"CREATE MATERIALIZED VIEW ")+
        name+" AS\nSELECT 1 AS id"+(p.driver==K::SunDb || p.driver==K::Oscar || p.driver==K::XuguDb || usesOracleSql(p.driver) || usesSchemaOnlyJdbc(p.driver)?" FROM dual;":p.driver==K::Db2?" FROM SYSIBM.SYSDUMMY1;":p.driver==K::Firebird?" FROM RDB$DATABASE;":";");
    if (p.driver==K::Impala && n.kind=="function") {
        if (n.tableProperties.value("impalaAggregate").toBool())
            return "CREATE AGGREGATE FUNCTION "+name+"(BIGINT) RETURNS BIGINT\n"
                "LOCATION 'hdfs:///path/aggregate.so' UPDATE_FN='Update' MERGE_FN='Merge';";
        return "CREATE FUNCTION "+name+"\nLOCATION 'hdfs:///path/function.jar'\nSYMBOL='com.example.ImpalaFunction';";
    }
    if ((p.driver==K::Hive || usesSparkObjectDialect(p.driver)) && n.kind=="function")
        return "CREATE FUNCTION "+name+" AS 'com.example.HiveFunction'\nUSING JAR 'hdfs:///path/function.jar';";
    if (p.driver==K::DatabricksSql && isRoutineObject(n.kind))
        return n.kind=="function" ? "CREATE FUNCTION "+name+"(p_value BIGINT) RETURNS BIGINT\nRETURN p_value;" :
            "CREATE PROCEDURE "+name+"(IN p_value BIGINT)\nLANGUAGE SQL\nSQL SECURITY INVOKER\nAS BEGIN\n    SELECT p_value AS result;\nEND;";
    if(usesGaussRoutines(original.driver) && n.kind=="procedure")return "CREATE PROCEDURE "+name+"(IN p_value integer)\nAS\nBEGIN\n    NULL;\nEND;";
    if(quesail::usesNativePostgres(p.driver))return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value integer)\nRETURNS integer\nLANGUAGE plpgsql\nAS $body$\nBEGIN\n    RETURN p_value;\nEND;\n$body$;":"CREATE PROCEDURE "+name+"(IN p_value integer)\nLANGUAGE plpgsql\nAS $body$\nBEGIN\n    RAISE NOTICE 'value: %', p_value;\nEND;\n$body$;";
    if(mysql(p.driver))return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value INT)\nRETURNS INT DETERMINISTIC\nBEGIN\n    RETURN p_value;\nEND":"CREATE PROCEDURE "+name+"(IN p_value INT)\nBEGIN\n    SELECT p_value AS result;\nEND";
    if(usesOracleSql(p.driver))return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value IN NUMBER)\nRETURN NUMBER AS\nBEGIN\n    RETURN p_value;\nEND;":"CREATE PROCEDURE "+name+"(p_value IN NUMBER) AS\nBEGIN\n    NULL;\nEND;";
    return n.kind=="function"?"CREATE FUNCTION "+name+"(@p_value int)\nRETURNS int AS\nBEGIN\n    RETURN @p_value;\nEND":"CREATE PROCEDURE "+name+" @p_value int AS\nBEGIN\n    SELECT @p_value AS result;\nEND";
}
QString normalizeOceanBaseTriggerDefiner(QString sql) {
    static const QRegularExpression account(
        R"(^([ \t\r\n]*CREATE\s+DEFINER\s*=\s*)([A-Za-z_][A-Za-z0-9_$]*)\s*@\s*([A-Za-z0-9%_.:-]+)(?=\s+TRIGGER\b))",
        QRegularExpression::CaseInsensitiveOption);
    const auto match = account.match(sql);
    if (match.hasMatch())
        sql.replace(match.capturedStart(), match.capturedLength(),
                    match.captured(1)+"'"+match.captured(2)+"'@'"+match.captured(3)+"'");
    return sql;
}

QString rewriteSourceTarget(const QString& sql,const ConnectionProfile& original,const CatalogNode& node){
    if (isGenericJdbc(original.driver)) {
        auto syntax=original;
        syntax.driver=genericJdbcPostgresObject(node) ? K::PostgreSQL : genericJdbcViewDialect(node);
        if (syntax.driver==K::Unknown) fail("此 JDBC 对象不支持定义编辑。");
        return rewriteSourceTarget(sql,syntax,node);
    }
    if (original.driver==K::Materialize) return rewriteMaterializeSource(node,sql);
    if (original.driver==K::RisingWave) return rewriteRisingWaveSource(node,sql);
    if (original.driver==K::KwDb) return kwdbRewriteSource(node,sql);
    if (original.driver==K::IoTDb) return iotdbSourceStatement(original,node,sql,false,true);
    if (original.driver==K::Tdengine) return tdengineSourceStatement(node,sql,false,true);
    if (original.driver==K::Teradata && node.kind=="trigger") return rewriteTeradataSource(sql,node);
    if(isPackageMember(node))return rewritePackageTarget(sql,original,packageMemberBody(node));
    if(isPackageObject(node.kind))return rewritePackageTarget(sql,original,node);
    if(isRoutineObject(node.kind) && hasSpecializedRoutineDesign(original.driver))return rewriteRoutineTarget(sql,original,node);
    auto p=original;if(isRoutineObject(node.kind) || (node.kind=="trigger" && routineSqlKind(p.driver)==K::MySQL))p.driver=routineSqlKind(p.driver);if(node.kind=="view")p.driver=viewSqlKind(p.driver);

    if(node.kind=="sequence")return rewriteSequenceTarget(sql,p,node);
    if(node.kind=="trigger" && supportsCrossDatabaseTriggers(p.driver))return rewriteTriggerTarget(sql,p,node);
    auto bytes=(original.driver==K::OceanBase && node.kind=="trigger"
        ? normalizeOceanBaseTriggerDefiner(sql) : sql).toUtf8();
    const auto span=definitionSpan(bytes,p.driver);
    const auto found=target(bytes.mid(span.begin,span.end-span.begin),p.driver);
    if (usesInformixObjectCatalog(p.driver) && found.kind!=node.kind)
        fail("Informix 定义的对象类型与所选对象不一致。");
    const auto &targetProfile = original.driver == K::HighGo && isSourceRelation(node.kind) ? original : p;
    bytes.replace(span.begin+found.begin,found.end-found.begin,qualified(targetProfile,node).toUtf8());
    return QString::fromUtf8(bytes);
}
namespace {
QString oracleFormalMode(const CatalogNode& parameter) {
    if (parameter.name == "RETURN" || parameter.detail.startsWith("RETURN ")) return "RETURN";
    return parameter.detail.section(' ', 0, 0);
}

QString oracleLocalType(QString type) {
    if (type == "VARCHAR2" || type == "VARCHAR" || type == "LONG") return "VARCHAR2(32767)";
    if (type == "NVARCHAR2") return "NVARCHAR2(16383)";
    if (type == "CHAR") return "CHAR(32767)";
    if (type == "NCHAR") return "NCHAR(16383)";
    if (type == "RAW" || type == "LONG RAW") return "RAW(32767)";
    if (type == "REF CURSOR") return "SYS_REFCURSOR";
    if (type == "PL/SQL BOOLEAN") return "BOOLEAN";
    if (type.startsWith("PL/SQL")) fail("该 PL/SQL 复合参数需要按定义手动填写调用");
    return type;
}

QString oracleInputExpression(QString value) {
    value = value.trimmed();
    if (value.isEmpty()) return "NULL";
    if (value.size() > 32767 || value.contains(QChar(0))) fail("参数表达式超出长度限制");
    const auto bytes = value.toUtf8();
    const auto lexed = sql::lex(bytes.toStdString(), sql::Dialect::Oracle);
    if (!lexed.diagnostics.empty() || lexed.tokens.empty()) fail("参数 SQL 表达式不完整");
    int parentheses = 0;
    for (const auto& token : lexed.tokens) {
        const auto item = bytes.mid(token.begin, token.end - token.begin);
        if (token.kind == sql::TokenKind::Comment) fail("参数表达式中请移除 SQL 注释");
        if (token.kind != sql::TokenKind::Symbol) continue;
        if (item == "(") ++parentheses;
        if (item == ")") --parentheses;
        if (item == ";" || parentheses < 0 || (item == "," && !parentheses))
            fail("每个参数只能填写一个 SQL 表达式");
    }
    if (parentheses) fail("参数表达式的括号未配对");
    return value;
}

QString buildOracleRoutineCall(const ConnectionProfile& profile, const SourceDefinition& definition,
                               const QHash<int, QString>* inputs) {
    const auto& node = definition.node;
    if (!isRoutineObject(node.kind) || node.schema.isEmpty() || node.object.isEmpty())
        fail("请选择已读取完整签名的 Oracle 函数或过程");
    const bool function = node.kind == "function";
    const bool legacyServer = profile.version == DatabaseVersion::Oracle11 ||
        profile.detectedVersion == DatabaseVersion::Oracle11;
    QStringList args, queryArgs, declarations, outputs, implicit, assignments;
    QString returnType;
    bool block = !function || (inputs && !legacyServer && profile.driver != K::OceanBaseOracle);
    if (inputs)
        for (auto it = inputs->cbegin(); it != inputs->cend(); ++it)
            if (it.key() < 0 || it.key() >= definition.parameters.size() ||
                !oracleRoutineInput(definition.parameters[it.key()]))
                fail("只能给 IN 或 IN OUT 参数填写初始值");
    const auto addOutput = [&](const QString& variable, const QString& type, const QString& alias) {
        if (type == "SYS_REFCURSOR") {
            implicit << "    IF " + variable + "%ISOPEN THEN SYS.DBMS_SQL.RETURN_RESULT(" +
                variable + "); END IF;";
        } else if (type == "BOOLEAN") {
            const auto text = variable + "_text";
            declarations << "    " + text + " VARCHAR2(5);";
            assignments << "    " + text + " := CASE WHEN " + variable +
                " THEN 'TRUE' WHEN NOT " + variable + " THEN 'FALSE' ELSE NULL END;";
            outputs << text + " AS " + alias;
        } else {
            outputs << variable + " AS " + alias;
        }
    };
    int ordinal = 0;
    for (int index = 0; index < definition.parameters.size(); ++index) {
        const auto& parameter = definition.parameters[index];
        const auto mode = oracleFormalMode(parameter);
        const auto space = parameter.detail.indexOf(' ');
        const auto type = oracleLocalType(space < 0 ? parameter.detail : parameter.detail.mid(space + 1));
        if (mode == "RETURN") {
            returnType = type;
            continue;
        }
        const auto variable = "v_p" + QString::number(++ordinal);
        const auto name = quoteIdentifier(parameter.name, profile.driver);
        const auto named = inputs ? name + " => " : QString{};
        const bool input = oracleRoutineInput(parameter);
        const bool output = mode == "OUT" || mode == "INOUT" || mode == "IN/OUT";
        const auto value = inputs ? inputs->value(index).trimmed() : QString{};
        if (value.compare("DEFAULT", Qt::CaseInsensitive) == 0) {
            if (mode != "IN" || !parameter.tableProperties.value("defaulted").toBool())
                fail(parameter.name + " 没有可使用的默认值");
            continue;
        }
        if (type.isEmpty() || parameter.name.isEmpty()) fail("目录未返回完整参数类型或名称");
        if (input && type == "SYS_REFCURSOR" && !value.isEmpty() && value.compare("NULL", Qt::CaseInsensitive) != 0)
            fail("游标输入请在完整调用中声明并 OPEN");
        const auto initial = input ? oracleInputExpression(value) : QString("NULL");
        auto comment = parameter.name + ' ' + parameter.detail;
        comment.replace("*/", "* /").replace('\n', ' ').replace('\r', ' ');
        const auto initializer = type == "SYS_REFCURSOR" ? QString{} : " := " + initial;
        declarations << "    " + variable + " " + type + initializer + "; -- " + comment;
        args << named + variable;
        if (!output) {
            const auto sqlValue = !inputs && isPackageMember(node) ? "CAST(NULL AS " + type + ")" : initial;
            queryArgs << named + sqlValue + " /* " + comment + " */";
        } else {
            block = true;
            addOutput(variable, type, name);
        }
        if (type == "BOOLEAN" || type == "SYS_REFCURSOR") block = true;
    }
    if (returnType == "SYS_REFCURSOR" || returnType == "BOOLEAN") block = true;
    const auto name = qualified(profile, node);
    if (!block) return "SELECT " + name + "(" + queryArgs.join(", ") + ") AS result FROM dual;";
    if (function) {
        if (returnType.isEmpty()) fail("无法读取函数返回类型，请重新读取定义");
        declarations << "    v_result " + returnType + ";";
        addOutput("v_result", returnType, "result");
    }
    if (legacyServer && (!outputs.isEmpty() || !implicit.isEmpty()))
        fail("Oracle 11 不支持隐式结果返回，请按定义使用客户端 OUT 参数调用");
    if (!outputs.isEmpty()) declarations << "    v_output SYS_REFCURSOR;";
    QStringList lines;
    if (!declarations.isEmpty()) lines << "DECLARE" << declarations;
    lines << "BEGIN" << "    " + QString(function ? "v_result := " : "") + name + "(" + args.join(", ") + ");";
    lines << assignments;
    if (!outputs.isEmpty())
        lines << "    OPEN v_output FOR SELECT " + outputs.join(", ") + " FROM dual;"
              << "    DBMS_SQL.RETURN_RESULT(v_output);";
    lines << implicit << "END;" << "/";
    return lines.join('\n');
}
}

bool oracleRoutineInput(const CatalogNode& parameter) {
    const auto mode = oracleFormalMode(parameter);
    return mode != "RETURN" && mode != "OUT" &&
        (mode == "IN" || mode == "INOUT" || mode == "IN/OUT" || !parameter.detail.contains(' '));
}

QString oracleRoutineCallSql(const ConnectionProfile& profile, const SourceDefinition& definition,
                             const QHash<int, QString>& inputs) {
    if (!usesOracleSql(profile.driver)) fail("参数化调用仅用于 Oracle 兼容连接");
    return buildOracleRoutineCall(profile, definition, &inputs);
}

QString sourceCallSql(const ConnectionProfile& original,const SourceDefinition& definition){
    if (original.driver==K::RisingWave && definition.node.kind=="function") {
        QStringList arguments;
        for (const auto& type : definition.node.tableProperties.value("risingWaveArgs").toStringList())
            arguments<<"CAST(NULL AS "+type+")";
        return "SELECT "+qualified(original,definition.node)+"("+arguments.join(", ")+");";
    }
    if (original.driver==K::Dremio) {
        QStringList arguments;
        for (const auto& parameter:definition.parameters)
            arguments<<"NULL /* "+QString(parameter.name).replace("*/","* /")+" */";
        return dremioFunctionCall(definition,arguments);
    }
    if (original.driver==K::KwDb) return kwdbSourceCall(definition);
    if (original.driver==K::Tdengine) return tdengineFunctionCall(definition);
    if (original.driver==K::IoTDb) return iotdbSourceCall(original,definition.node);
    if(definition.node.kind=="trigger")fail("触发器由表的 INSERT / UPDATE / DELETE 自动触发，不能直接调用");
    if (original.driver==K::Phoenix && definition.node.kind=="function") {
        QStringList arguments;
        for (const auto& parameter:definition.parameters) {
            const auto value=parameter.tableProperties.value("phoenixDefaultSql").toString();
            arguments<<(value.isEmpty()?"NULL /* "+parameter.name+" "+parameter.detail.mid(3)+" */":value);
        }
        return "SELECT "+quoteIdentifier(definition.node.object,original.driver)+"("+arguments.join(", ")+") AS result;";
    }
    if(original.driver==K::Exasol && definition.node.kind=="function") return exasolFunctionCall(definition);
    if(original.driver==K::Teradata && isRoutineObject(definition.node.kind)) return teradataSourceCallSql(definition);
    if(isPackageObject(definition.node.kind))fail("请选择包中具体的函数或过程编写调用 SQL");
    if(isH2Family(original.driver) && definition.creationContext.value("overloads").toInt()>1)
        fail("此 H2 ALIAS 含多个 Java 重载，请按定义选择参数个数后手动编写调用");
    if ((usesTypedPgwireValues(original.driver) || usesPostgresJdbcBindings(original.driver)) && definition.creationContext.contains("pgCallOverloaded"))
        return postgresRoutineCallSql(definition);
    if (original.driver==K::SQLServer && definition.creationContext.contains("sqlServerModuleType"))
        return sqlServerRoutineCallSql(definition,{});
    if(usesOlapRoutines(original.driver))return olapRoutineCall(definition);
    if(original.driver==K::Databend)return databendRoutineCallSql(definition);
    if(original.driver==K::Vertica)return verticaRoutineCallSql(definition);
    if(usesStandardRoutines(original.driver))return standardRoutineCallSql(original,definition);
    if(usesVendorRoutines(original.driver))return vendorRoutineCallSql(original,definition);
    if (original.driver==K::Hive || usesSparkObjectDialect(original.driver) || original.driver==K::Impala)
        return "SELECT "+qualified(original,definition.node)+"(/* 填写函数参数 */) AS result;";
    if (original.driver==K::DatabricksSql) return databricksCallSql(original,definition);
    auto p=original;if(isRoutineObject(definition.node.kind) || (definition.node.kind=="trigger" && routineSqlKind(p.driver)==K::MySQL))p.driver=routineSqlKind(p.driver);

    if (usesOracleSql(p.driver)) return buildOracleRoutineCall(p, definition, nullptr);
    auto n=definition.node;if(p.driver==K::DuckDb && definition.creationContext["overloads"].toInt()>1)fail("此宏包含多个重载，请按完整定义选择参数签名并编写调用");if(n.kind=="trigger")fail("触发器由表的 INSERT / UPDATE / DELETE 自动触发，不能直接调用");auto name=original.driver==K::IvorySql?qualified(original,n):qualified(p,n);QStringList args,setup,outputs;int count=0;
    auto comment=[](QString value){return value.replace("*/","* /").replace('\n',' ').replace('\r',' ');};
    bool hasOutput=false;
    for(auto parameter:definition.parameters){auto detail=parameter.detail;auto split=detail.indexOf(' ');auto mode=split<0?QString("IN"):detail.left(split);auto type=split<0?detail:detail.mid(split+1);if(parameter.name=="RETURN" || mode=="RETURN")continue;++count;auto variable="@p"+QString::number(count);bool output=mode=="OUT" || mode=="INOUT" || mode=="IN/OUT";hasOutput|=output;
        if(mysql(p.driver) && n.kind=="procedure"){setup<<"SET "+variable+" = NULL; -- "+comment(parameter.name+" "+detail);args<<variable;if(output)outputs<<variable+" AS "+quoteIdentifier(parameter.name,p.driver);}
        else if(p.driver==K::SQLServer && n.kind=="procedure"){if(!QRegularExpression("^@[\\p{L}_][\\p{L}\\p{N}_@$#]*$").match(parameter.name).hasMatch())fail("参数名称需要手动填写");args<<parameter.name+" = NULL";}
        else if(p.driver==K::Redshift){if(mode!="OUT")args<<"CAST(NULL AS "+type+") /* "+comment(parameter.name+" "+detail)+" */";}
        else if((n.kind=="procedure" || mode!="OUT") && !(p.driver==K::Firebird && mode=="OUT"))args<<(quesail::usesNativePostgres(p.driver) && mode=="VARIADIC"?"VARIADIC ":"")+QString("NULL")+(quesail::usesNativePostgres(p.driver)?"::"+type:QString{})+" /* "+comment(parameter.name+" "+detail)+" */";
    }
    if(p.driver==K::Firebird) {
        const auto call=name+"("+args.join(", ")+")";
        return n.kind=="function"?"SELECT "+call+" AS result FROM RDB$DATABASE;":
            definition.creationContext["selectable"].toBool()?"SELECT * FROM "+call+";":"EXECUTE PROCEDURE "+call+";";
    }
    if(p.driver==K::Db2 && n.kind=="function")return "VALUES "+name+"("+args.join(", ")+");";
    if(p.driver==K::SQLServer && n.kind=="procedure")return "EXEC "+name+(args.isEmpty()?QString{}:" "+args.join(", "))+";";
    auto sql=setup.join('\n');if(!sql.isEmpty())sql+='\n';sql+=(n.kind=="function"?((quesail::usesNativePostgres(p.driver) && hasOutput) || (p.driver==K::DuckDb && definition.creationContext["tableMacro"].toBool())?"SELECT * FROM ":"SELECT "):"CALL ")+name+"("+args.join(", ")+");";if(!outputs.isEmpty())sql+="\nSELECT "+outputs.join(", ")+";";return sql;
}
namespace {
QString genericJdbcViewName(const CatalogNode& node,K kind) {
    if (kind==K::Unknown || !isSourceRelation(node.kind)) fail("请选择支持编辑的 JDBC 视图。");
    const auto identifier=[kind](const QString& name) {
        const auto length=kind==K::PostgreSQL ? name.toUtf8().size() : name.size();
        if (name.trimmed().isEmpty() || length>(kind==K::PostgreSQL ? 63 : 128) ||
            std::any_of(name.cbegin(),name.cend(),[](QChar ch){return ch.category()==QChar::Other_Control;}))
            fail("视图标识符为空、超长或含控制字符。");
        return quoteIdentifier(name,kind);
    };
    return identifier(node.schema)+'.'+identifier(node.object);
}

K requireGenericJdbcViewScope(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto kind=genericJdbcViewDialect(node);
    const auto names=readGenericJdbcNames(db,cancel);
    if (kind==K::Unknown || !names.writable || !names.usesSchema || names.quote!="\"" ||
        names.catalog!=node.database || genericJdbcStructuralDialect(names.product,names.version)!=kind)
        fail("JDBC 目录、数据库产品或写入能力已变化，请刷新后重新选择。");
    genericJdbcViewName(node,kind);
    return kind;
}

QString genericJdbcViewIdentity(Database& db,const CatalogNode& node,K kind,const Cancellation& cancel) {
    QString sql;
    QVector<QVariant> parameters{node.schema,node.object};
    if (kind==K::PostgreSQL)
        sql="SELECT c.oid::text FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=? AND c.relname=? AND c.relkind='v' AND c.relpersistence='p'";
    else {
        sql="SELECT t.TABLE_NAME FROM INFORMATION_SCHEMA.TABLES t WHERE t.TABLE_SCHEMA=? AND t.TABLE_NAME=? "
            "AND t.TABLE_TYPE='VIEW' AND t.TABLE_CATALOG=?";
        parameters<<node.database;
        if (kind==K::H2) sql+=" AND t.TABLE_CLASS='org.h2.table.TableView'";
    }
    const auto found=db.executeBound(sql,parameters,{2,8192,1024},cancel);
    if (found.cancelled || cancel->load()) fail("视图目录读取已停止。");
    if (!found.error.isEmpty()) fail(found.error);
    if (found.truncated || found.cellTruncated || found.rows.size()!=1 ||
        found.rows.front().value(0).toString().isEmpty()) fail("未能唯一定位普通视图，请刷新目录。");
    return found.rows.front().value(0).toString();
}

SourceDefinition readGenericJdbcView(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                     const Cancellation& cancel) {
    const auto kind=requireGenericJdbcViewScope(db,node,cancel);
    if (node.kind=="materializedView")
        return readPostgresMaterializedView(db,profile,node,cancel);
    const auto id=genericJdbcViewIdentity(db,node,kind,cancel);
    if (kind==K::PostgreSQL && !node.key.isEmpty() && node.key!=id)
        fail("PostgreSQL 视图身份已变化，请刷新目录。");
    auto syntax=profile;
    syntax.driver=kind;
    auto result=readSourceDefinition(db,syntax,node,cancel);
    if (genericJdbcViewIdentity(db,node,kind,cancel)!=id)
        fail("读取期间视图身份发生变化，请刷新目录。");
    if (kind==K::PostgreSQL) result.node.key=id;
    const auto names=readGenericJdbcNames(db,cancel);
    result.node.tableProperties["jdbcViewProduct"]=names.product;
    result.node.tableProperties["jdbcViewVersion"]=names.version;
    return result;
}

}

QString genericJdbcViewSaveSql(const CatalogNode& node,const QString& sql,bool existing) {
    const auto kind=genericJdbcViewDialect(node);
    const auto name=genericJdbcViewName(node,kind);
    if (sql.contains(QChar::Null) || sql.toUtf8().size()>4*1024*1024) fail("视图定义超长或含空字符。");
    const auto bytes=sql.toUtf8();
    std::string error;
    if (!sql::isSingleStatement(bytes.toStdString(),dialect(kind),error)) fail(QString::fromStdString(error));
    auto tokens=design::tokens(sql,kind);
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),tokens.end());
    const auto word=[&](int i,const QString& expected) {
        return i<tokens.size() && tokens[i].kind==sql::TokenKind::Word &&
            tokens[i].text.compare(expected,Qt::CaseInsensitive)==0;
    };
    const bool materialized=node.kind=="materializedView";
    const auto view=word(1,"OR") && word(2,"REPLACE") ? 3 : 1;
    if (!word(0,"CREATE") || (materialized ? (!word(1,"MATERIALIZED") || !word(2,"VIEW")) : !word(view,"VIEW")))
        fail("请提交与对象类型一致的单条 CREATE VIEW 定义。");
    const auto found=target(bytes,kind);
    if (found.kind!=node.kind || found.ifNotExists || found.name!=node.object ||
        (!found.schema.isEmpty() && found.schema!=node.schema) || !found.database.isEmpty())
        fail("视图定义必须与当前 Schema 和名称一致。");
    auto statement=bytes;
    statement.replace(found.begin,found.end-found.begin,name.toUtf8());
    return createMode(QString::fromUtf8(statement),kind,existing && !materialized,kind==K::HsqlDb);
}

namespace {
SourceDesignResult applyGenericJdbcView(const ConnectionProfile& profile,const SourceDefinition& before,
                                       const CatalogNode& node,const QString& sql,bool remove,const Cancellation& cancel) {
    SourceDesignResult out;
    out.definition=before;
    std::unique_ptr<Database> db;
    bool transactional=false, submitted=false, committing=false;
    try {
        if (profile.readOnly || profile.http.enabled) fail("此连接不允许修改视图。");
        if (cancel->load()) fail("操作已停止");
        const auto kind=genericJdbcViewDialect(node);
        if (before.exists && (before.node.kind!=node.kind || before.node.schema!=node.schema ||
            before.node.database!=node.database || before.node.object!=node.object))
            fail("视图身份已变化，请重新打开编辑器。");
        if (remove && !before.exists) fail("请先读取视图定义。");
        const auto name=genericJdbcViewName(node,kind);
        const auto statement=remove ? sourceDropSql(profile,node) : genericJdbcViewSaveSql(node,sql,before.exists);
        auto connection=profile;
        connection.advanced.initialSql.clear();
        db=connectDatabase(connection);
        requireGenericJdbcViewScope(*db,node,cancel);
        const bool materialized=node.kind=="materializedView";
        if (materialized && before.exists && !remove)
            return replacePostgresMaterializedView(*db,connection,before,node,statement,cancel);
        const auto transact=[&](TransactionAction action,const Cancellation& token) {
            const auto result=db->transaction(action,token);
            if (result.cancelled || token->load()) fail("操作已停止");
            if (!result.error.isEmpty()) fail(result.error);
        };
        if (kind==K::PostgreSQL) {
            transact(TransactionAction::Begin,cancel);
            transactional=true;
            checked(*db,"SET LOCAL lock_timeout = '5s'",cancel);
            // Deparse with a stable path, including qualification for application objects.
            checked(*db,"SET LOCAL search_path = pg_catalog",cancel);
            if (before.exists && materialized)
                checked(*db,"ALTER MATERIALIZED VIEW "+name+" OWNER TO "+
                    quoteIdentifier(before.creationContext.value("pgMatOwner").toString(),kind),cancel);
            else if (before.exists)
                checked(*db,"LOCK TABLE ONLY "+name+" IN ACCESS EXCLUSIVE MODE",cancel);
        } else {
            db->setQuerySchema(node.schema,cancel);
        }
        if (before.exists) {
            const auto live=readGenericJdbcView(*db,connection,before.node,cancel);
            if (before.sql!=live.sql || before.node.key!=live.node.key || before.creationContext!=live.creationContext)
                fail("视图定义已被修改，请重新读取。");
        }
        if (kind==K::PostgreSQL)
            checked(*db,"SET LOCAL search_path = "+quoteIdentifier(node.schema,kind)+", pg_catalog",cancel);
        submitted=true;
        checked(*db,statement,cancel);
        if (transactional) {
            committing=true;
            transact(TransactionAction::Commit,cancel);
            transactional=false;
        }
        out.applied=true;
        out.deleted=remove;
        out.definition.node=node;
        out.definition.exists=!remove;
        if (!remove) {
            try {
                out.definition=readSourceDefinition(*db,connection,node,cancel);
            } catch (const std::exception& e) {
                out.refreshError=QString::fromUtf8(e.what());
                out.definition.sql=statement;
            }
        }
    } catch (const std::exception& e) {
        out.error=QString::fromUtf8(e.what());
        out.cancelled=cancel->load();
        if (transactional && db) {
            try {
                const auto rollback=db->transaction(TransactionAction::Rollback,cancellation());
                out.rolledBack=!committing && !rollback.cancelled && rollback.error.isEmpty();
            } catch (...) {}
        }
        out.partial=committing || (!transactional && submitted && db && (out.cancelled || !db->healthy()));
    }
    return out;
}
}

QString sourceDropSql(const ConnectionProfile& original,const CatalogNode& n){
    if (original.driver==K::GBase8a && n.kind=="materializedView")
        return gbaseMaterializedViewCommand(original,n,false);
    if (isGenericJdbc(original.driver) && genericJdbcPostgresObject(n)) {
        auto syntax=original;
        syntax.driver=K::PostgreSQL;
        return sourceDropSql(syntax,n)+" RESTRICT";
    }
    if (isGenericJdbc(original.driver))
        return QString(n.kind=="materializedView" ? "DROP MATERIALIZED VIEW " : "DROP VIEW ")+
            genericJdbcViewName(n,genericJdbcViewDialect(n))+" RESTRICT";
    if (original.driver==K::Materialize) return materializeObjectSql(n,true);
    if (original.driver==K::RisingWave) return risingWaveSourceDrop(n);
    if (original.driver==K::KwDb) return kwdbSourceDrop(n);
    if (original.driver==K::Tdengine) return tdengineSourceDrop(n);
    if (original.driver==K::IoTDb) return iotdbSourceDrop(original,n);
    if (original.driver==K::Teradata && n.kind=="trigger") return teradataSourceDropSql(n);
    if (hasOlapWorkbench(original.driver) && n.kind=="materializedView") return "DROP MATERIALIZED VIEW "+olapName(original,n);
    if (original.driver==K::Impala && n.kind=="function") return impalaFunctionDropSql(original,n);
    if(isPackageMember(n))fail("包成员请通过完整包规范和包体增删");
    if(isPackageObject(n.kind))return packageDropSql(original,n);
    if((isRoutineObject(n.kind) || n.kind=="trigger") && !supportsSourceDesign(original.driver,n.kind))fail("此数据库不支持此对象的定义编辑");
    if(isRoutineObject(n.kind) && hasSpecializedRoutineDesign(original.driver))return routineDropSql(original,n);
    if (original.driver==K::ArgoDb && n.kind=="materializedView" && n.tableProperties.value("argoMaterializedV2").toBool())
        return "DROP VIEW "+transwarpQualifiedName(original,n);
    auto p=original;if(isRoutineObject(n.kind) || (n.kind=="trigger" && routineSqlKind(p.driver)==K::MySQL))p.driver=routineSqlKind(p.driver);if(n.kind=="view")p.driver=viewSqlKind(p.driver);
if(n.kind=="sequence")return sequenceDropSql(p,n);if(n.kind=="trigger" && supportsCrossDatabaseTriggers(p.driver))return triggerDropSql(p,n);auto name=(original.driver==K::HighGo || (original.driver==K::IvorySql && isRoutineObject(n.kind)))?qualified(original,n):qualified(p,n);if(quesail::usesNativePostgres(p.driver) && isRoutineObject(n.kind)){if(n.key.isEmpty() || !QRegularExpression("^[0-9]+$").match(n.key).hasMatch())fail("删除 PostgreSQL 例程需要精确 OID / 参数签名，请重新读取");name+="("+n.detail+")";}return "DROP "+QString(n.kind=="materializedView"?(p.driver==K::ClickHouse || usesStandardMySqlDialect(p.driver)?"VIEW":"MATERIALIZED VIEW"):n.kind.toUpper())+" "+name+(n.kind=="view" && (isH2Family(p.driver) || p.driver==K::HsqlDb)?" RESTRICT":"");}
SourceDefinition readSourceDefinition(Database& db,const ConnectionProfile& original,const CatalogNode& node,const Cancellation& cancel){
    if (original.driver==K::GBase8a && node.kind=="materializedView")
        return readGbaseMaterializedView(db,original,node,cancel);
    if (isGenericJdbc(original.driver)) {
        if (genericJdbcPostgresObject(node)) {
            const auto names=readGenericJdbcNames(db,cancel);
            if (!genericJdbcPostgresScope(names,node))
                fail("此操作需要实际连接到 PostgreSQL 12+，并且当前 Catalog 与所选对象一致。");
            auto scoped=node;
            scoped.tableProperties["jdbcPostgresWritable"]=genericJdbcPostgresScope(names,node,true);
            checked(db,"SET search_path = pg_catalog",cancel);
            auto syntax=original;
            syntax.driver=K::PostgreSQL;
            if (node.kind=="trigger") return readTriggerDefinition(db,syntax,scoped,cancel);
            if (!isRoutineObject(node.kind) || !node.key.toUInt()) fail("请选择带精确 OID 的 JDBC 例程。");
            const auto result=db.executeBound(
                "SELECT pg_catalog.pg_get_functiondef(p.oid),p.xmin::text,pg_catalog.pg_get_function_identity_arguments(p.oid),"
                "p.prorettype IN ('pg_catalog.trigger'::regtype,'pg_catalog.event_trigger'::regtype) "
                "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                "WHERE p.oid=(?::text)::oid AND n.nspname=? AND p.proname=? AND p.prokind::text=?",
                {node.key,node.schema,node.object,node.kind=="procedure"?"p":"f"},{2,4*1024*1024,1024*1024},cancel);
            if (result.cancelled || cancel->load()) fail("已停止读取定义。");
            if (!result.error.isEmpty()) fail(result.error);
            const auto row=result.rows.value(0);
            if (result.truncated || result.cellTruncated || result.rows.size()!=1 ||
                row.value(0).toString().isEmpty() || row.value(1).toString().isEmpty())
                fail("JDBC 例程定义不可见或身份已变化。");
            SourceDefinition out;
            out.node=scoped;
            out.node.detail=row.value(2).toString();
            out.sql=row.value(0).toString();
            out.exists=true;
            out.creationContext["jdbcPostgresRevision"]=row.value(1).toString();
            const auto triggerReturn=row.value(3).toString();
            if (QStringList{"t","true","1"}.contains(triggerReturn))
                out.creationContext["pgCallUnavailable"]="触发函数由所属触发器调用。";
            readPostgresRoutineCall(db,syntax,out,cancel,true);
            return out;
        }
        if (genericJdbcViewDialect(node)==K::PostgreSQL) checked(db,"SET search_path = pg_catalog",cancel);
        return readGenericJdbcView(db,original,node,cancel);
    }
    if (isInterSystems(original.driver) && node.kind=="view") return readInterSystemsView(db,original,node,cancel);
    if (original.driver==K::Materialize) return readMaterializeSource(db,node,cancel);
    if (original.driver==K::RisingWave) return readRisingWaveSource(db,node,cancel);
    if (original.driver==K::H2 && node.kind=="materializedView") return readH2MaterializedSource(db,original,node,cancel);
    if (original.driver==K::Dremio && node.kind=="function") return readDremioFunction(db,node,cancel);
    if ((usesInformixObjectCatalog(original.driver) && (node.kind=="view" || node.kind=="trigger")) ||
        (original.driver==K::GBase8s && node.kind=="materializedView"))
        return readInformixSource(db,node,cancel);
    if (original.driver==K::Redshift && isSourceRelation(node.kind)) return readRedshiftView(db,original,node,cancel);
    if (original.driver==K::Oscar && isSourceRelation(node.kind)) return readOscarView(db,original,node,cancel);
    if (original.driver==K::SunDb && node.kind=="view") return readSunDbView(db,original,node,cancel);
    if (original.driver==K::XuguDb && node.kind=="view") {
        if (node.schema.isEmpty() || node.object.isEmpty()) fail("请选择具有明确模式的虚谷视图。");
        const auto native=db.executeBound(
            "SELECT v.VIEW_ID,v.DEFINE,v.OPTION,CASE WHEN v.VALID THEN 1 ELSE 0 END,"
            "CASE WHEN v.IS_SYS THEN 1 ELSE 0 END,v.COMMENTS,v.CREATE_TIME "
            "FROM ALL_VIEWS v JOIN ALL_SCHEMAS s ON s.DB_ID=v.DB_ID AND s.SCHEMA_ID=v.SCHEMA_ID "
            "WHERE v.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME=? AND v.VIEW_NAME=?",
            {node.schema,node.object},{2,4*1024*1024,2*1024*1024},cancel);
        if (native.cancelled || cancel->load()) fail("操作已停止。");
        if (!native.error.isEmpty()) fail(native.error);
        if (native.truncated || native.cellTruncated || native.rows.size()!=1 ||
            native.rows.front().size()!=7) fail("未能唯一读取虚谷视图。");
        const auto& row=native.rows.front();
        const auto id=row[0].toString();
        if (id.isEmpty() || (!node.key.isEmpty() && node.key!=id)) fail("视图身份已变化，请刷新目录。");
        auto source=row[1].toString().trimmed();
        if (source.isEmpty()) fail("服务器没有返回可读取的视图定义。");
        SourceDefinition definition;
        definition.node=node;
        definition.node.key=id;
        definition.exists=true;
        definition.creationContext["xuguViewCreated"]=row[6].toString();
        definition.creationContext["xuguViewValid"]=row[3].toBool();
        if (row[4].toBool()) {
            definition.creationContext["readOnlyDefinition"]=true;
            definition.creationContext["readOnlyReason"]="虚谷系统视图仅供查看。";
        }
        if (!source.startsWith("CREATE ",Qt::CaseInsensitive)) {
            const auto columns=readJdbcTable(db,node,cancel,false,true);
            QStringList names;
            for (const auto& column:columns.columns) names<<quoteIdentifier(column.name,original.driver);
            while (source.endsWith(';')) source.chop(1);
            source="CREATE VIEW "+viewQualifiedName(original,node)+" ("+names.join(", ")+") AS\n"+source;
            if (row[2].toInt()==1) source+=" WITH READ ONLY";
            if (row[2].toInt()==2) source+=" WITH CHECK OPTION";
            if (!row[5].isNull()) source+=" COMMENT "+literal(row[5].toString(),original.driver);
            source+=";";
        }
        definition.sql=source;
        return definition;
    }
    if (original.driver==K::KwDb) return readKwDbSource(db,original,node,cancel);
    if (original.driver==K::QuestDb && isSourceRelation(node.kind)) return readQuestDbSource(db,node,cancel);
    if (original.driver==K::Tdengine) return readTdengineSource(db,node,cancel);
    if (original.driver==K::IoTDb) return readIoTDbSource(db,original,node,cancel);
    if (original.driver==K::Teradata && node.kind=="trigger") return readTeradataSource(db,node,cancel);
    if (original.driver==K::SapHana && node.kind=="view") {
        SourceDefinition definition;
        definition.node=node;
        definition.exists=true;
        definition.sql=readHanaViewDefinition(db,original,node,cancel);
        return definition;
    }
    if (isSpanner(original.driver) && node.kind=="view") {
        SourceDefinition definition;
        definition.node=node;
        definition.exists=true;
        definition.sql=readSpannerObjectDdl(db,original,node,cancel);
        return definition;
    }
    if (original.driver==K::BigQuery && isSourceRelation(node.kind)) {
        const auto relation=readBigQueryTable(db,original,node,cancel,true);
        if (relation.rawSql.isEmpty()) fail("BigQuery 未返回完整视图定义。");
        SourceDefinition out;
        out.exists=true;
        out.node=node;
        out.sql=relation.rawSql;
        out.creationContext["identity"]=relation.node.key;
        out.creationContext["etag"]=relation.node.tableProperties.value("etag").toString();
        return out;
    }
    if (original.driver==K::Impala && (node.kind=="view" || node.kind=="function"))
        return readImpalaSource(db,original,node,cancel);
    if (usesSparkObjectDialect(original.driver) && (node.kind=="view" || node.kind=="function"))
        return readSparkSource(db,original,node,cancel);
    if ((original.driver==K::Hive && (isSourceRelation(node.kind) || node.kind=="function")) ||
        (usesTranswarpWarehouse(original.driver) && isSourceRelation(node.kind)))
    {
        auto definition=readHiveSource(db,original,node,cancel);
        if (usesTranswarpWarehouse(original.driver) && node.kind=="materializedView") {
            definition.creationContext["readOnlyDefinition"]=true;
            definition.creationContext["readOnlyReason"]="请从对象菜单调整物化视图的更新设置。";
        }
        return definition;
    }
    if (original.driver==K::DatabricksSql && (isSourceRelation(node.kind) || isRoutineObject(node.kind)))
        return readDatabricksSource(db,original,node,cancel);
    if (usesGaussCatalog(original.driver) && node.kind=="materializedView")
        return readOpenGaussMaterializedView(db,original,node,cancel);
    if (original.driver==K::CockroachDb && node.kind=="materializedView")
        return readCockroachMaterializedView(db,original,node,cancel);
    if ((usesPostgresCatalogDdl(original.driver) || original.driver==K::YugabyteDb || (usesRenamedPostgresCatalog(original.driver))) && node.kind=="materializedView") {
        if (original.driver==K::TimescaleDb) {
            if (auto aggregate=readTimescaleContinuousAggregate(db,node,cancel)) return *aggregate;
            if (node.tableProperties.value("timescaleContinuous").toBool())
                fail("连续聚合已变化，请刷新目录。");
        }
        return readPostgresMaterializedView(db,original,node,cancel);
    }
    if(isPackageMember(node))return readPackageMember(db,original,node,cancel);
    if(isPackageObject(node.kind))return readPackageDefinition(db,original,node,cancel);
    if((isRoutineObject(node.kind) || node.kind=="trigger") && !supportsSourceDesign(original.driver,node.kind))fail("此数据库不支持此对象的定义编辑");
    if(isRoutineObject(node.kind) && hasSpecializedRoutineDesign(original.driver))return readRoutineDefinition(db,original,node,cancel);
    auto p=original;if(isRoutineObject(node.kind) || (node.kind=="trigger" && routineSqlKind(p.driver)==K::MySQL))p.driver=routineSqlKind(p.driver);if(node.kind=="view")p.driver=viewSqlKind(p.driver);

    if(node.kind=="sequence")return readSequenceDefinition(db,p,node,cancel);
    if (p.driver==K::Ignite2 && node.kind=="view") {
        SourceDefinition out;
        out.node=node;
        out.exists=true;
        const auto query=ignite2ViewQuery(db,node,cancel);
        if (query.isEmpty() && !isSystemCatalogNode(p.driver,node))
            fail("Ignite 2 目录未返回用户视图查询。");
        if (isSystemCatalogNode(p.driver,node)) {
            out.creationContext["readOnlyDefinition"]=true;
            out.creationContext["readOnlyReason"]="Ignite 2 系统视图由引擎维护。";
        }
        if (!query.isEmpty()) out.sql="CREATE VIEW "+qualified(p,node)+" AS\n"+query;
        return out;
    }
    if (p.driver == K::PolarDbX && node.kind == "materializedView") {
        SourceDefinition out;
        out.node = node;
        out.exists = true;
        out.sql = readPolarDbXMaterializedViewDefinition(db,p,node,cancel);
        out.creationContext["readOnlyDefinition"] = true;
        out.creationContext["readOnlyReason"] = "PolarDB-X 使用单独保存的查询定义。要修改查询，请安排重新创建。";
        return out;
    }
    if(node.kind=="trigger" && supportsCrossDatabaseTriggers(p.driver))return readTriggerDefinition(db,p,node,cancel);
    if (p.driver == K::Dameng && node.kind == "materializedView") {
        const auto sql = "SELECT DBMS_METADATA.GET_DDL('MATERIALIZED_VIEW'," +
            literal(node.object, p.driver) + "," + literal(node.schema, p.driver) + ") FROM SYS.SYSDUAL";
        const auto result = checked(db, sql, cancel, {2, 4 * 1024 * 1024, 1024 * 1024});
        const auto definition = result.rows.value(0).value(0).toString().trimmed();
        if (result.truncated || result.cellTruncated || result.rows.size() != 1 || definition.isEmpty())
            fail("未能完整读取达梦物化视图的定义");
        SourceDefinition source;
        source.node = node;
        source.sql = definition;
        source.exists = true;
        return source;
    }
    if ((usesOracleSql(p.driver) || p.driver == K::GoldenDb) && node.kind == "materializedView")
        return readOracleMaterializedView(db, p, node, cancel);
    if(usesSchemaOnlyJdbc(original.driver) && isRoutineObject(node.kind)) {
        const auto r=checked(db,"SELECT DBMS_METADATA.GET_DDL("+literal(node.kind.toUpper(),p.driver)+","+literal(node.object,p.driver)+","+literal(node.schema,p.driver)+") FROM dual",cancel,{2,4*1024*1024,1024*1024});
        if(r.truncated || r.cellTruncated || r.rows.size()!=1)fail("未能完整读取例程源码");
        SourceDefinition d;d.node=node;d.exists=true;d.sql=r.rows[0].value(0).toString();
        if(d.sql.trimmed().isEmpty())fail("无权读取完整对象定义");
        d.debugSql=d.sql;
        if (original.driver == K::YashanDb) {
            const auto source = db.executeBound("SELECT text FROM SYS.ALL_SOURCE WHERE owner=? AND name=? AND type IN " +
                QString(node.kind=="function" ? "('FUNCTION','UDF')" : "('PROCEDURE')"),
                {node.schema,node.object}, {2,2*1024*1024,1024*1024}, cancel);
            if (source.error.isEmpty() && !source.truncated && !source.cellTruncated && source.rows.size()==1)
                d.debugSql=source.rows.front().value(0).toString();
        }
        d.sql=rewriteSourceTarget(d.sql,p,node);
        auto args=node;args.kind="parameters";
        const auto parameters=loadCatalog(db,original,args,cancel);
        if(!parameters.error.isEmpty() || parameters.truncated || parameters.cancelled)fail("未能完整读取例程参数："+parameters.error);
        d.parameters=parameters.nodes;return d;
    }
    if (p.driver==K::Phoenix && node.kind=="function") {
        const auto rows=checked(db,definitionSql(p,node),cancel,{512,4*1024*1024,65536});
        if (rows.truncated || rows.cellTruncated || rows.rows.isEmpty()) fail("未读取到完整的 Phoenix 函数目录。");
        QString className,jar,resultType;
        int count=-1;
        QStringList arguments;
        QVector<CatalogNode> parameters;
        const auto type=[](const QString& value) {
            static const QRegularExpression valid(R"(^[A-Z][A-Z_0-9]*(?: ARRAY)?$)");
            if (!valid.match(value.toUpper()).hasMatch()) fail("Phoenix 函数字段类型无效。");
            return value.toUpper();
        };
        const auto literal=[](QString value) {return "'"+value.replace("'","''")+"'";};
        for (const auto& row:rows.rows) {
            if (row.value(0).isNull()) {
                if (count!=-1) fail("Phoenix 目录存在多个同名函数。");
                className=row.value(1).toString();
                jar=row.value(2).toString();
                resultType=type(row.value(3).toString());
                count=row.value(4).toInt();
                continue;
            }
            auto arg=type(row.value(0).toString());
            if (row.value(5).toBool()) arg+=" ARRAY";
            CatalogNode parameter;
            parameter.kind="parameter";
            parameter.name=QString("arg_%1").arg(parameters.size()+1);
            parameter.detail="IN "+arg;
            if (!row.value(7).isNull() && !arg.endsWith(" ARRAY")) {
                try { parameter.tableProperties["phoenixDefaultSql"]=phoenixScalarSql(row.value(7),arg); }
                catch (const std::exception&) { /* Keep the registered default in the definition. */ }
            }
            parameters<<parameter;
            if (row.value(6).toBool()) arg+=" CONSTANT";
            const QStringList labels{" DEFAULTVALUE="," MINVALUE="," MAXVALUE="};
            for (int i=0;i<labels.size();++i)
                if (!row.value(i+7).isNull()) arg+=labels[i]+literal(row[i+7].toString());
            arguments<<arg;
        }
        if (className.isEmpty() || count!=arguments.size()) fail("Phoenix 函数定义或参数缺失。");
        SourceDefinition result;
        result.node=node;
        result.exists=true;
        result.sql="CREATE FUNCTION "+quoteIdentifier(node.object,p.driver)+"("+arguments.join(", ")+") RETURNS "+
            resultType+" AS "+literal(className)+(jar.isEmpty()?QString{}:" USING JAR "+literal(jar))+";";
        result.parameters=parameters;
        result.creationContext["editorHint"]="可替换 Java 函数注册。JAR 和类必须已部署到 Phoenix；调用前请填写所需参数。";
        return result;
    }
    if (p.driver==K::Phoenix && node.kind=="view") {
        const auto result=checked(db,definitionSql(p,node),cancel,{2,4*1024*1024,2*1024*1024});
        if (result.rows.size()!=1 || result.truncated || result.cellTruncated)
            fail("未读取到唯一的 Phoenix 视图。");
        SourceDefinition definition;
        definition.node=node;
        definition.exists=true;
        const auto query=result.rows.front().value(0).toString();
        definition.creationContext["phoenixSequence"]=result.rows.front().value(1).toString();
        try {
            definition.sql=phoenixNativeDdl(db,p,node,cancel);
        } catch (const std::exception&) {
            if (cancel->load()) throw;
            definition.sql=query.startsWith("SELECT",Qt::CaseInsensitive) ?
                "CREATE VIEW "+qualified(p,node)+" AS\n"+query : "-- "+qualified(p,node)+" · Phoenix 视图\n"+query;
        }
        definition.creationContext["editorHint"]="使用 ALTER VIEW 增删普通字段。原有查询条件和主键由 Phoenix 保持。";
        return definition;
    }
    if (p.driver==K::Vertica && node.kind=="view") {
        const auto result=checked(db,definitionSql(p,node),cancel,{2,4*1024*1024,2*1024*1024});
        if (result.truncated || result.cellTruncated || result.rows.size()!=1 || result.rows.front().value(0).toString().trimmed().isEmpty())
            fail("未读取到完整视图定义。");
        SourceDefinition out;
        out.node=node;
        out.exists=true;
        const auto relation=readTableDefinition(db,p,node,cancel,false);
        QStringList names;
        for (const auto& field:relation.columns) names<<quoteIdentifier(field.name,p.driver);
        out.sql="CREATE VIEW "+qualified(p,node)+" ("+names.join(", ")+")"+
            (result.rows.front().value(1).toBool()?" INCLUDE SCHEMA PRIVILEGES":" EXCLUDE SCHEMA PRIVILEGES")+
            " AS\n"+result.rows.front().value(0).toString();
        return out;
    }
    if(!supportsSourceDesign(p.driver,node.kind) && !(node.kind=="materializedView" && supportsMaterializedViewRefresh(p.driver)))fail("此对象不支持定义编辑");SourceDefinition out;out.node=node;QueryLimits limits;limits.maxRows=2;limits.maxCellBytes=1048576;limits.maxBytes=4*1024*1024;auto query=definitionSql(original,node);
    if(quesail::usesNativePostgres(p.driver) && isRoutineObject(node.kind)){if(!QRegularExpression("^[0-9]+$").match(node.key).hasMatch())fail("请从对象树重新选择对应的例程签名");}
    if (p.driver == K::ClickHouse && node.kind == "materializedView") {
        out.node.key = readClickHouseViewIdentity(db, p, node, cancel);
        if (out.node.key.isEmpty()) {
            out.creationContext["readOnlyDefinition"] = true;
            out.creationContext["readOnlyReason"] = "视图没有稳定的 UUID，请使用 SQL 管理。";
        }
    }
    const auto teradataView=p.driver==K::Teradata && node.kind=="view";
    if (teradataView) limits.maxRows=512;
    const auto result = checked(db, query, cancel, limits);
    if(result.truncated || result.cellTruncated)fail("对象定义超过完整读取上限，未载入不完整内容");
    if(result.rows.isEmpty() || (!teradataView && result.rows.size()!=1))fail("对象不存在或无法唯一定位");int column=0;
    if(mysql(p.driver) || (node.kind=="materializedView" && (p.driver==K::Databend || hasOlapWorkbench(p.driver))) || (node.kind=="view" && (isAnalyticalMySql(p.driver) || p.driver==K::Databend))){column=-1;for(int i=0;i<result.columns.size();++i){auto name=result.columns[i].toLower();if((isRoutineObject(node.kind) || isSourceRelation(node.kind)) && (name=="character_set_client" || name=="collation_connection" || name=="database collation"))out.creationContext[name]=result.rows[0][i].toString();if(name=="create "+node.kind || (node.kind=="materializedView" && ((hasOlapWorkbench(p.driver) && name=="create materialized view") || (p.driver==K::GreatSql && name=="create materialized view") || ((usesStandardMySqlDialect(p.driver) || p.driver==K::PolarDbMySql) && name=="create view") || (p.driver==K::OceanBase && (name=="create view" || name=="create table")))) || (node.kind=="view" && p.driver==K::Databend && name=="create table") || (node.kind=="trigger" && name=="sql original statement"))column=i;if(name=="sql_mode")out.sqlMode=result.rows[0][i].toString();}if(column<0)fail("服务器未返回完整 CREATE 定义");}
    if((p.driver==K::CockroachDb || p.driver==K::Dremio) && node.kind=="view")column=1;
    if (p.driver==K::Exasol && node.kind=="view") {
        const auto scope=result.rows.front().value(1).toString();
        if (!scope.isEmpty()) out.creationContext["exaScope"]=scope;
    }
    if(column>=result.rows[0].size())fail("服务器未返回完整 CREATE 定义");
    out.sql=result.rows[0][column].toString();
    if (p.driver==K::Teradata && node.kind=="view") {
        for (qsizetype row=1;row<result.rows.size();++row) out.sql+=result.rows[row].value(column).toString();
        out.sql=out.sql.trimmed();
        if (out.sql.startsWith("REPLACE ",Qt::CaseInsensitive)) out.sql.replace(0,7,"CREATE");
    }
    if(out.sql.trimmed().isEmpty())fail("无权读取完整对象定义，或对象定义已加密");out.exists=true;
    if (p.driver==K::PrestoSql && node.kind=="materializedView") {
        out.creationContext["readOnlyDefinition"]=true;
        out.creationContext["readOnlyReason"]="使用另存新版编辑查询。PrestoSQL 350 原位替换会重建存储并重置授权。";
    }
    if (p.driver==K::Derby && node.kind=="view") {
        const auto id=result.rows.front().value(1).toString().trimmed();
        if (QUuid(id).isNull() || (!node.key.isEmpty() && node.key!=id))
            fail("Derby 视图身份发生变化，请刷新目录。");
        out.node.key=id;
        out.creationContext["derbyViewId"]=id;
        out.creationContext["derbyCompileSchema"]=result.rows.front().value(2).toString();
        out.sql=rewriteSourceTarget(out.sql,p,node);
    }
    if (p.driver==K::Exasol && node.kind=="view") out.sql=rewriteSourceTarget(out.sql,p,node);
    if ((usesStandardMySqlDialect(p.driver) || p.driver == K::OceanBase || p.driver == K::PolarDbMySql) &&
        isSourceRelation(node.kind) &&
        isMySqlMaterializedViewDefinition(out.sql) != (node.kind == "materializedView"))
        fail("视图类型已变化，请刷新目录后重新选择。");
    if (node.kind=="materializedView" && p.driver==K::GreatSql) {
        out.creationContext["readOnlyDefinition"] = true;
        out.creationContext["readOnlyReason"] = "查询定义可查看。物化视图结构由创建语句确定，注释可在属性中调整。";
    }
    if(node.kind=="view" && p.driver==K::SQLServer){
        const auto context=checked(db,"SELECT uses_ansi_nulls,uses_quoted_identifier,CASE WHEN EXISTS(SELECT 1 "
            "FROM sys.indexes i WHERE i.object_id=m.object_id AND i.index_id=1) THEN 1 ELSE 0 END,m.object_id "
            "FROM sys.sql_modules m WHERE m.object_id=OBJECT_ID("+literal(qualified(p,node),p.driver)+",N'V')",
            cancel,{2,1048576,8192});
        if(context.truncated || context.cellTruncated || context.rows.size()!=1 || context.rows[0].size()!=4)fail("未能完整读取视图会话设置");
        out.creationContext={{"ansiNulls",context.rows[0][0].toBool()},{"quotedIdentifier",context.rows[0][1].toBool()}};
        const auto id=context.rows[0][3].toString();
        if (!node.key.isEmpty() && id!=node.key) fail("视图身份已变化，请刷新目录。");
        out.creationContext["sqlServerViewId"]=id;
        if (context.rows[0][2].toInt() == 1) {
            try {
                out.creationContext["sqlServerViewIndexes"]=QJsonArray::fromStringList(
                    readSqlServerViewIndexReplay(db,node,id.toInt(),cancel));
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                out.creationContext["readOnlyDefinition"]=true;
                out.creationContext["readOnlyReason"]=QString::fromUtf8(error.what());
            }
        }
    }
    if (node.kind=="trigger") {
        out.creationContext = readMysqlTriggerContext(db,p,node,cancel);
        out.node.key = out.creationContext["table"].toString();
        if (original.driver==K::GoldenDb) {
            if (const auto state = goldenDbTriggerState(db,node,cancel); state) {
                out.creationContext["enabled"] = *state;
                if (!*state) {
                    out.creationContext["readOnlyDefinition"] = true;
                    out.creationContext["readOnlyReason"] = "先启用触发器，再编辑定义。";
                }
            }
        }
        if (p.driver==K::GreatSql) {
            for (int i=0; i<result.columns.size(); ++i) {
                if (result.columns[i].compare("Status",Qt::CaseInsensitive)!=0 &&
                    result.columns[i].compare("Trigger_Status",Qt::CaseInsensitive)!=0) continue;
                const auto state = result.rows.front().value(i).toString().toUpper();
                if (state=="ENABLED" || state=="DISABLED") out.creationContext["enabled"] = state=="ENABLED";
            }
            if (out.creationContext["enabled"].isBool() && !out.creationContext["enabled"].toBool()) {
                out.creationContext["readOnlyDefinition"] = true;
                out.creationContext["readOnlyReason"] = "触发器已停用。定义可查看，启用状态可在对象菜单中管理。";
            }
        }
    }
    if (p.driver==K::IvorySql && node.kind=="view") {
        static const QRegularExpression forceView(R"(^\s*CREATE(?:\s+OR\s+REPLACE)?\s+FORCE\s+VIEW\b)",
                                                   QRegularExpression::CaseInsensitiveOption);
        if (forceView.match(out.sql).hasMatch()) {
            const auto settings=db.executeBound(
                "SELECT f.ident_case::text FROM pg_catalog.pg_force_view f "
                "JOIN pg_catalog.pg_class c ON c.oid=f.fvoid "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1 AND c.relname=$2",
                {node.schema,node.object},{2,8192,512},cancel);
            if (settings.cancelled || cancel->load()) fail("操作已停止");
            if (!settings.error.isEmpty()) fail(settings.error);
            const auto mode=settings.rows.value(0).value(0).toString();
            if (settings.truncated || settings.cellTruncated || settings.rows.size()!=1 ||
                !QStringList{"n","i","l"}.contains(mode)) fail("无法核对 FORCE VIEW 保存时的标识符模式。");
            out.creationContext["ivoryForceViewMode"]=mode=="i" ? "interchange" : mode=="l" ? "lowercase" : "normal";
            out.creationContext["definitionNotice"]="此 FORCE VIEW 的依赖尚未就绪。保存可更新已存定义，可在依赖修复后编译。";
            out.sql=rewriteSourceTarget(out.sql,p,node);
            return out;
        }
    }
    if (usesPostgresCompatibleSql(p.driver) && p.driver!=K::CockroachDb && node.kind=="view") {
        const PostgresCatalogNames names(p.driver);
        const auto catalog=[&](const QString& suffix) {
            return usesRenamedPostgresCatalog(p.driver) ? names.object(suffix) : "pg_"+suffix;
        };
        const auto scope="s.nspname="+literal(node.schema,p.driver)+" AND c.relname="+literal(node.object,p.driver);
        const auto options=checked(db,"SELECT option FROM "+catalog("class")+" c JOIN "+
            catalog("namespace")+" s ON s.oid=c.relnamespace CROSS JOIN unnest(c.reloptions) AS option WHERE "+scope,
            cancel,{100,1048576,8192});
        if (options.truncated || options.cellTruncated) fail("视图选项超过完整读取上限");
        QStringList values;
        static const QRegularExpression viewOption("^(security_barrier|security_invoker|check_option)=(true|false|local|cascaded)$");
        for (const auto& row:options.rows) {
            const auto option=row.value(0).toString();
            if (!viewOption.match(option).hasMatch()) fail("视图含无法完整保留的选项");
            values<<option;
        }
        const auto columns=checked(db,"SELECT a.attname FROM "+catalog("attribute")+" a JOIN "+
            catalog("class")+" c ON c.oid=a.attrelid JOIN "+catalog("namespace")+
            " s ON s.oid=c.relnamespace WHERE "+scope+" AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum",
            cancel,{4096,1048576,8192});
        if (columns.truncated || columns.cellTruncated || columns.rows.isEmpty()) fail("未能完整读取视图字段");
        QStringList columnNames;
        for (const auto& row:columns.rows)
            columnNames<<quoteIdentifier(row.value(0).toString(),original.driver == K::HighGo ? K::HighGo : p.driver);
        out.sql="CREATE OR REPLACE VIEW "+qualified(original.driver == K::HighGo ? original : p,node)+" ("+columnNames.join(", ")+")"+
            (values.isEmpty()?QString{}:" WITH ("+values.join(", ")+")")+" AS\n"+out.sql;
    }
    if (p.driver == K::Firebird && node.kind == "view") {
        const auto relationId = result.rows.front().value(1).toString();
        if (relationId.isEmpty()) fail("未能确认 Firebird 视图身份");
        out.creationContext["relationId"] = relationId;
        const auto columns = checked(db, "SELECT TRIM(TRAILING FROM RDB$FIELD_NAME) FROM RDB$RELATION_FIELDS "
            "WHERE RDB$RELATION_NAME=" + literal(node.object, p.driver) + " ORDER BY RDB$FIELD_POSITION",
            cancel, {4096, 1048576, 8192});
        if (columns.truncated || columns.cellTruncated || columns.rows.isEmpty()) fail("未能完整读取视图字段");
        QStringList names;
        for (const auto& row : columns.rows) names << quoteIdentifier(row.front().toString(), p.driver);
        out.sql = "CREATE VIEW " + qualified(p, node) + " (" + names.join(", ") + ") AS\n" + out.sql.trimmed();
    }
    if((isH2Family(p.driver) || p.driver==K::HsqlDb) && node.kind=="view") {
        const auto columns=checked(db,"SELECT COLUMN_NAME FROM INFORMATION_SCHEMA.COLUMNS WHERE TABLE_SCHEMA="+
            literal(node.schema,p.driver)+" AND TABLE_NAME="+literal(node.object,p.driver)+" ORDER BY ORDINAL_POSITION",cancel,{4096,1048576,8192});
        if(columns.truncated || columns.cellTruncated || columns.rows.isEmpty())fail("未能完整读取视图字段");
        QStringList names;for(const auto& row:columns.rows)names<<quoteIdentifier(row[0].toString(),p.driver);
        out.sql="CREATE VIEW "+qualified(p,node)+" ("+names.join(", ")+") AS\n"+out.sql;
        if (p.driver==K::HsqlDb) {
            const auto option=result.rows.front().value(1).toString();
            if (!QStringList{"NONE","LOCAL","CASCADED"}.contains(option))
                fail("HyperSQL 未完整返回视图的 CHECK OPTION。");
            static const QRegularExpression checkSuffix(R"(\bWITH\s+(?:(?:LOCAL|CASCADED)\s+)?CHECK\s+OPTION\s*;?\s*\z)",
                QRegularExpression::CaseInsensitiveOption);
            if (option!="NONE" && !checkSuffix.match(out.sql).hasMatch())
                out.sql+="\nWITH "+option+" CHECK OPTION";
        }
    }
    if ((usesNativePostgres(p.driver) || p.driver == K::OpenGauss) && node.kind == "materializedView") {
        if (p.driver == K::OpenGauss) {
            const auto mode = checked(db,
                "SELECT CASE WHEN m.ivm THEN 1 ELSE 0 END FROM pg_catalog.gs_matview m JOIN pg_catalog.pg_class c ON c.oid=m.matviewid "
                "JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace WHERE c.relkind='m' AND s.nspname=" +
                literal(node.schema, p.driver) + " AND c.relname=" + literal(node.object, p.driver), cancel, limits);
            if (mode.rows.size() != 1) fail("未能确认物化视图的刷新类型");
            out.creationContext["incremental"] = mode.rows.front().value(0).toBool();
        }
        out.sql = QString(out.creationContext["incremental"].toBool()
            ? "CREATE INCREMENTAL MATERIALIZED VIEW " : "CREATE MATERIALIZED VIEW ") + qualified(p, node) + " AS\n" + out.sql;
    }
    if(node.kind=="view"){const auto identity=target(out.sql.toUtf8(),p.driver);if(identity.kind!="view")fail("此对象不是普通视图，请使用对应的专用操作");}
    if (isRoutineObject(node.kind) && (usesTypedPgwireValues(original.driver) || usesPostgresJdbcBindings(original.driver))) {
        readPostgresRoutineCall(db,original,out,cancel);
        if (original.driver==K::HighGo && node.kind=="function" &&
            QStringList{"sql","plpgsql"}.contains(out.creationContext.value("pgRoutineLanguage").toString())) {
            auto bytes = out.sql.toUtf8();
            const auto parsed = sql::lex(bytes.toStdString(), sql::Dialect::PostgreSQL);
            if (parsed.diagnostics.empty()) {
                const auto head = target(bytes,K::PostgreSQL);
                int depth = 0;
                for (const auto &token : parsed.tokens) {
                    if (token.begin < std::size_t(head.end) || token.kind == sql::TokenKind::Comment) continue;
                    const auto word = bytes.mid(token.begin,token.end-token.begin);
                    if (word == "(") ++depth;
                    else if (word == ")") --depth;
                    else if (depth==0) {
                        // Some Oracle-mode servers deparse SQL functions with RETURN.
                        if (token.kind==sql::TokenKind::Word && word.compare("RETURN",Qt::CaseInsensitive)==0)
                            bytes.replace(token.begin,token.end-token.begin,"RETURNS");
                        break;
                    }
                }
                out.sql = QString::fromUtf8(bytes);
            }
        }
        if (original.driver==K::IvorySql)
            out.creationContext["ivoryCaseSwitch"]=ivorySqlInterchangesCase(db,cancel);
        return out;
    }
    if(isRoutineObject(node.kind) && usesNativePostgres(p.driver)){
        auto source=checked(db,"SELECT prosrc FROM pg_proc WHERE oid="+node.key,cancel,{1,1024*1024,1024*1024});
        if(!source.rows.isEmpty())out.debugSql=source.rows[0][0].toString();
    }
    if(isRoutineObject(node.kind) && p.driver==K::SQLServer) {
        const auto options=checked(db,"SELECT m.uses_ansi_nulls,m.uses_quoted_identifier,o.type,o.object_id "
            "FROM sys.sql_modules m JOIN sys.objects o ON o.object_id=m.object_id WHERE m.object_id=OBJECT_ID(" +
            literal(qualified(p,node),p.driver)+")",cancel,{2,4096,1024});
        if(options.rows.size()!=1 || options.truncated || options.cellTruncated)fail("未能完整读取例程创建选项");
        const auto& context=options.rows.front();
        out.creationContext={{"ansiNulls",context.value(0).toBool()},{"quotedIdentifier",context.value(1).toBool()},
                             {"sqlServerModuleType",context.value(2).toString().trimmed()},
                             {"sqlServerObjectId",context.value(3).toString()}};
        out.parameters=readSqlServerRoutineParameters(db,node,cancel);
        return out;
    }
    if (isRoutineObject(node.kind) && usesOracleSql(original.driver)) {
        auto source=checked(db,"SELECT text FROM all_source WHERE owner="+literal(node.schema,p.driver)+" AND name="+literal(node.object,p.driver)+" AND type="+literal(node.kind.toUpper(),p.driver)+" ORDER BY line",cancel,{50000,4*1024*1024,65536});
        if (source.truncated || source.cellTruncated) fail("未能完整读取例程调试源码");
        for (const auto& row : source.rows) out.debugSql += row[0].toString();
        if(out.debugSql.toUtf8().size()>1024*1024)fail("调试源码超过 1 MB 上限");
    }
    if (isRoutineObject(node.kind)) {
        auto parametersNode = node;
        parametersNode.kind = "parameters";
        const bool maria = original.driver == K::MariaDB;
        if (isMySqlFamily(original.driver) && original.driver != K::TiDB)
            parametersNode.tableProperties["routineType"] = node.kind.toUpper();
        const auto parameters = loadCatalog(db,original,parametersNode,cancel);
        if (!parameters.error.isEmpty()) fail(parameters.error);
        if (parameters.truncated || parameters.cancelled) fail("未能完整读取例程参数。");
        out.parameters = parameters.nodes;
        if (maria) {
            const auto version = mariaDbVersionNumbers(db.serverVersion());
            if (version && *version >= std::make_pair(11,8) && *version < std::make_pair(12,2) &&
                out.sql.contains("DEFAULT",Qt::CaseInsensitive)) {
                const auto modes = out.sqlMode.split(',');
                sql::compiler::LanguageOptions options;
                options.mariaDbVersion = version;
                options.mysqlAnsiQuotes = modes.contains("ANSI_QUOTES");
                options.mysqlNoBackslashEscapes = modes.contains("NO_BACKSLASH_ESCAPES");
                options.shouldStop = [cancel] { return cancel->load(); };
                const auto dialect = modes.contains("ORACLE") ? sql::compiler::Dialect::Oracle : sql::compiler::Dialect::MariaDB;
                const auto parsed = sql::compiler::compileRoutine(dialect,out.sql.toStdString(),options);
                const int first = node.kind == "function" ? 1 : 0;
                if (parsed.ok() && int(parsed.ast.parameters.size()) == out.parameters.size() - first) {
                    for (int i = first; i < out.parameters.size(); ++i) {
                        const auto& symbol = parsed.ast.symbols.at(parsed.ast.parameters.at(i-first));
                        auto& parameter = out.parameters[i];
                        if (parameter.name.compare(QString::fromStdString(symbol.name),Qt::CaseInsensitive) == 0 &&
                            symbol.initializer.end > symbol.initializer.begin)
                            parameter.tableProperties["defaulted"] = true;
                    }
                }
            }
        }
        if (original.driver == K::Doltgres)
            out.node.detail = routineInputTypeSignature(out.parameters);
        if (original.driver == K::IvorySql) {
            const bool mode = ivorySqlInterchangesCase(db,cancel);
            out.creationContext["ivoryCaseSwitch"] = mode;
            out.node.tableProperties["ivoryCaseSwitch"] = mode;
        }
    }
    return out;
}
SourceDesignResult applySourceChanges(const ConnectionProfile& original,const SourceDefinition& before,const CatalogNode& node,const QString& sql,bool remove,const Cancellation& cancel){
    const bool postgresJdbc=isGenericJdbc(original.driver) && genericJdbcPostgresObject(node);
    if (isGenericJdbc(original.driver) && !postgresJdbc) return applyGenericJdbcView(original,before,node,sql,remove,cancel);
    if (postgresJdbc && node.kind=="trigger") return applyTriggerChanges(original,before,node,sql,remove,cancel);
    if (original.driver==K::Materialize) return applyMaterializeSource(original,before,node,sql,remove,cancel);
    if (original.driver==K::RisingWave) return applyRisingWaveSource(original,before,node,sql,remove,cancel);
    if ((usesInformixObjectCatalog(original.driver) && (node.kind=="view" || node.kind=="trigger")) ||
        (original.driver==K::GBase8s && node.kind=="materializedView"))
        return applyInformixSource(original,before,node,sql,remove,cancel);
    if (original.driver==K::KwDb) return applyKwDbSource(original,before,node,sql,remove,cancel);
    if (original.driver==K::QuestDb && isSourceRelation(node.kind)) return applyQuestDbSource(original,before,node,sql,remove,cancel);
    if (original.driver==K::Tdengine) return applyTdengineSource(original,before,node,sql,remove,cancel);
    if (original.driver==K::IoTDb) return applyIoTDbSource(original,before,node,sql,remove,cancel);
    if (original.driver==K::Teradata && node.kind=="trigger") return applyTeradataSource(original,before,node,sql,remove,cancel);
    if(isPackageMember(node))return applyPackageMember(original,before,node,sql,remove,cancel);
    if(isPackageObject(node.kind))return applyPackageChanges(original,before,node,sql,remove,cancel);
    if(isRoutineObject(node.kind) && hasSpecializedRoutineDesign(original.driver))return applyRoutineChanges(original,before,node,sql,remove,cancel);
    auto p=original;if(postgresJdbc)p.driver=K::PostgreSQL;else if(isRoutineObject(node.kind) || (node.kind=="trigger" && routineSqlKind(p.driver)==K::MySQL))p.driver=routineSqlKind(p.driver);if(node.kind=="view")p.driver=viewSqlKind(p.driver);

    if(node.kind=="sequence")return applySequenceChanges(p,before,node,sql,remove,cancel);
    if(node.kind=="trigger" && supportsCrossDatabaseTriggers(p.driver))return applyTriggerChanges(p,before,node,sql,remove,cancel);
    SourceDesignResult out;out.definition=before;std::unique_ptr<Database> db;bool transaction=false,dropped=false,commitAttempted=false,ddlAttempted=false,created=false;QStringList grants;auto connection=original;
    const bool goldenMaterialized = p.driver == K::GoldenDb && node.kind == "materializedView";
    const bool replaceExternalFunction=(p.driver==K::Hive || p.driver==K::Impala) && node.kind=="function" && before.exists && !remove;
    const bool derbyView=p.driver==K::Derby && node.kind=="view";
    const bool interSystemsView=isInterSystems(p.driver) && node.kind=="view";
    const bool replaceTdSqlView = p.driver == K::TdSql && node.kind == "view" && before.exists && !remove;
    QString stagedViewDrop;
    if(node.kind=="trigger" && before.exists && !before.creationContext["charset"].toString().isEmpty())connection.advanced.charset=before.creationContext["charset"].toString();
    if((isRoutineObject(node.kind) || isSourceRelation(node.kind)) && mysql(p.driver) && before.exists && !before.creationContext["character_set_client"].toString().isEmpty())connection.advanced.charset=before.creationContext["character_set_client"].toString();
    try{if(!supportsSourceDesign(original.driver,node))fail("不支持此对象类型");if(p.readOnly)fail("只读连接不能修改对象");if(p.http.enabled)fail("HTTP 隧道不支持对象设计会话，请使用直连或 SSH");if(!supportsSourceDesign(p.driver,node.kind))fail("不支持此对象类型");if(remove && !before.exists)fail("对象尚未创建");
        if (postgresJdbc) {
            connection.advanced.initialSql.clear();
            if (before.exists && (before.node.kind!=node.kind || before.node.database!=node.database ||
                before.node.schema!=node.schema || before.node.object!=node.object || before.node.key!=node.key))
                fail("JDBC 例程身份已变化，请重新读取。");
        }
        if (interSystemsView) {
            if (node.schema.isEmpty() || isSystemCatalogNode(p.driver,node))
                fail("请选择用户命名空间下的普通视图。");
            connection=scopeDatabase(original,node);
            connection.advanced.initialSql.clear();
        }
        if (isSpanner(p.driver)) {
            if (isSystemCatalogNode(p.driver,node)) fail("Spanner 系统对象仅供查看。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::Ignite2) {
            if (node.kind!="view" || node.schema.isEmpty() || isSystemCatalogNode(p.driver,node))
                fail("请选择 Ignite 2 用户 Schema 下的普通视图。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::H2 && node.kind=="materializedView") {
            if (node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(p.driver,node))
                fail("请选择 H2 用户物化视图。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::Dremio) {
            if (isSystemCatalogNode(p.driver,node) || (node.schema.isEmpty() && node.kind!="function"))
                fail("请选择 Dremio 用户路径。");
            if (before.exists && (before.node.schema!=node.schema || before.node.kind!=node.kind || before.node.object!=node.object))
                fail("对象身份已变化，请重新加载。");
            connection.advanced.initialSql.clear();
        }
        if (isTrinoFamily(p.driver) && isSourceRelation(node.kind)) {
            auto target = node;
            if (target.database.isEmpty()) target.database = p.database;
            if (target.database.isEmpty() || target.schema.isEmpty() ||
                target.schema.compare("system", Qt::CaseInsensitive) == 0 || isSystemCatalogNode(p.driver, target))
                fail("请选择用户 Catalog 和 Schema 下的对象");
            connection.database = target.database;
            connection.advanced.initialSql.clear();
        }
        const bool cockroachView = node.kind == "materializedView" && p.driver==K::CockroachDb;
        const bool postgresMaterializedView = node.kind == "materializedView" && (usesPostgresCatalogDdl(p.driver) ||
            p.driver==K::YugabyteDb || usesPostgresJdbcBindings(p.driver));
        const bool clickHouseMaterializedView = node.kind == "materializedView" && p.driver == K::ClickHouse;
        const bool heatWaveView = node.kind == "materializedView" && usesStandardMySqlDialect(p.driver);
        const bool oceanBaseView = node.kind == "materializedView" && p.driver == K::OceanBase;
        const bool polarView = node.kind == "materializedView" && p.driver == K::PolarDbMySql;
        const bool polarXView = node.kind == "materializedView" && p.driver == K::PolarDbX;
        const bool greatSqlView = node.kind == "materializedView" && p.driver == K::GreatSql;
        const bool greatSqlRoutine = p.driver == K::GreatSql && (isRoutineObject(node.kind) || node.kind=="trigger");
        if ((greatSqlRoutine || (original.driver==K::GoldenDb && node.kind=="trigger")) &&
            !remove && before.exists && before.creationContext["readOnlyDefinition"].toBool())
            fail(before.creationContext["readOnlyReason"].toString());
        if ((clickHouseMaterializedView || heatWaveView || oceanBaseView || polarView || polarXView || greatSqlView || p.driver == K::YashanDb) && isSystemCatalogNode(p.driver, node)) fail("此菜单只操作用户对象");
        if (clickHouseMaterializedView && before.exists && !hasClickHouseMaterializedViewIdentity(before.node))
            fail("请刷新目录并选择具有 UUID 的物化视图");
        if(isSourceRelation(node.kind) && before.exists && (before.node.kind!=node.kind || before.node.object!=node.object ||
            before.node.database!=node.database || before.node.schema!=node.schema))
            fail("编辑目标与原对象不一致，请重新打开对象；重命名请使用导航菜单");
        if ((hasOlapWorkbench(p.driver) || hasAnalyticalJdbcWorkbench(p.driver)) && isSystemCatalogNode(p.driver,node)) fail("此菜单只操作用户对象。");
        if(!remove && before.exists && node.kind=="materializedView" && !clickHouseMaterializedView && !heatWaveView && !postgresMaterializedView && !cockroachView && p.driver!=K::Snowflake && p.driver!=K::DatabricksSql && p.driver!=K::BigQuery && p.driver!=K::Trino)
            fail("修改物化视图定义请先生成专用迁移 SQL");
        QString statement;if(!remove){if(sql.contains(QChar(0)))fail("对象定义包含空字符");const auto bytes=sql.toUtf8();if(bytes.size()>4*1024*1024)fail("定义超过 4 MB");
            const auto span=definitionSpan(bytes,p.driver);
            const auto definition=bytes.mid(span.begin,span.end-span.begin);
            const auto found=target(definition,p.driver);
            if (p.driver==K::Phoenix && !(before.exists && node.kind=="view") &&
                !QString::fromUtf8(definition).trimmed().startsWith("CREATE",Qt::CaseInsensitive))
                fail("请提交 Phoenix 的 CREATE 定义。");
            if(isSourceRelation(node.kind) && found.ifNotExists)fail("保存对象请移除 IF NOT EXISTS，以免误认或跳过已有对象");
            auto schema=(analyticalJdbcDatabaseScope(p.driver) || mysql(p.driver) || isAnalyticalMySql(p.driver) || p.driver==K::ClickHouse || p.driver==K::Databend || p.driver==K::Impala)?(node.database.isEmpty()?p.database:node.database):(p.driver==K::Dremio ? dremioQualifiedPath(dremioPathParts(node.schema)) : node.schema);const auto matches=[&](const QString& a,const QString& b){return a==b || ((original.driver==K::DatabricksSql || original.driver==K::Hive || usesTranswarpWarehouse(original.driver) || usesSparkObjectDialect(original.driver) || original.driver==K::Impala) && a.compare(b,Qt::CaseInsensitive)==0) || (original.driver==K::IvorySql && a==ivorySqlIdentifierCase(b));};if(found.kind!=node.kind || !matches(found.name,node.object) || (!found.schema.isEmpty() && !matches(found.schema,schema)) || (!found.database.isEmpty() && !matches(found.database,(p.driver==K::BigQuery ? p.database.section('.',0,0) : isTrinoFamily(p.driver) && node.database.isEmpty()?p.database:node.database))))fail("定义中的对象名称 / 类型与当前对象不一致，请在新建对象时填写对应名称");
            const std::string_view view(definition.constData(),definition.size());
            if(p.driver==K::DatabricksSql || p.driver==K::Hive || usesTranswarpWarehouse(p.driver) || usesSparkObjectDialect(p.driver) || p.driver==K::Impala || (!span.compound && !sql::isCompoundDefinition(view,dialect(p.driver)))){std::string error;if(!sql::isSingleStatement(view,dialect(p.driver),error))fail(QString::fromStdString(error));}
            if (p.driver==K::Phoenix && before.exists && node.kind=="view") {
                const auto tokens=design::tokens(QString::fromUtf8(definition),K::Phoenix);
                const auto word=[&](qsizetype i,const QString& expected) {
                    return tokens.value(i).kind==sql::TokenKind::Word &&
                        tokens.value(i).text.compare(expected,Qt::CaseInsensitive)==0;
                };
                const auto action=std::find_if(tokens.cbegin(),tokens.cend(),[&](const auto& token){return token.begin>=found.end;});
                const auto position=std::distance(tokens.cbegin(),action);
                if (!word(0,"ALTER") || !word(1,"VIEW") || found.schema!=node.schema ||
                    (!word(position,"ADD") && !(word(position,"DROP") && word(position+1,"COLUMN"))) ||
                    std::any_of(action,tokens.cend(),[](const auto& token) {
                        return token.kind==sql::TokenKind::Word && token.text.compare("PRIMARY",Qt::CaseInsensitive)==0;
                    }))
                    fail("已保存的 Phoenix 视图只接受针对原对象的 ALTER VIEW ADD 或 DROP COLUMN。");
                statement=QString::fromUtf8(definition);
            } else if (clickHouseMaterializedView && before.exists)
                statement = clickHouseMaterializedViewAlterSql(p, node, QString::fromUtf8(definition), before.sql);
            else
                statement=createMode(rewriteSourceTarget(QString::fromUtf8(definition),p,node),p.driver,before.exists && p.driver!=K::SQLite && !derbyView && !postgresMaterializedView && !cockroachView && !replaceTdSqlView && !replaceExternalFunction && !(mysql(p.driver) && (isRoutineObject(node.kind) || node.kind=="trigger")),heatWaveView || ((p.driver==K::HsqlDb || p.driver==K::Impala || hasOlapWorkbench(p.driver) || interSystemsView) && node.kind=="view"));
            if (postgresJdbc) {
                const auto words=design::tokens(QString::fromUtf8(definition),p.driver);
                const auto first=std::find_if(words.cbegin(),words.cend(),[](const auto& part) {
                    return part.kind!=sql::TokenKind::Comment;
                });
                if (first==words.cend() || first->text.compare("CREATE",Qt::CaseInsensitive)!=0 ||
                    found.ifNotExists || !found.database.isEmpty())
                    fail("只接受当前 Schema 中单条 CREATE FUNCTION 或 CREATE PROCEDURE 定义。");
                std::string singleError;
                if (!sql::isSingleStatement(view,dialect(p.driver),singleError))
                    fail(QString::fromStdString(singleError));
            }
        }
        if (p.driver==K::Phoenix) connection.advanced.initialSql.clear();
        if (p.driver==K::Impala) {
            if (!node.database.isEmpty()) connection.database=node.database;
            connection.advanced.initialSql.clear();
            if (isSystemCatalogNode(p.driver,node)) fail("Impala 系统对象仅供查看。");
            if (!remove && node.kind=="function") {
                if (statement.contains("hdfs:///path/")) fail("请填写 Impala 函数的实际库文件位置。");
                auto identity=impalaFunctionIdentity(node,statement);
                if (replaceExternalFunction) {
                    if (before.creationContext.value("readOnlyDefinition").toBool())
                        fail(before.creationContext.value("readOnlyReason").toString());
                    auto key=before.node.key;
                    key.remove(QRegularExpression("\\s+"));
                    if (key.compare(identity.key,Qt::CaseInsensitive)!=0 ||
                        before.node.tableProperties.value("impalaAggregate").toBool()!=identity.tableProperties.value("impalaAggregate").toBool())
                        fail("替换 Impala 函数时请保留原重载签名和函数类型。");
                }
            }
        }
        if (usesSparkObjectDialect(p.driver)) {
            connection=scopeSparkCatalog(std::move(connection),node.database);
            connection.advanced.initialSql.clear();
            if (isSystemCatalogNode(p.driver,node)) fail("Spark 系统对象仅供查看。");
            if (node.kind=="function" && !remove) {
                if (node.database!="spark_catalog" && !node.database.isEmpty())
                    fail("Spark 永久 Java 函数仅在会话 Catalog 中注册。");
                if (statement.contains("hdfs:///path/function.jar"))
                    fail("请填写 Spark 函数的实际 JAR 路径。");
                if (before.exists && before.creationContext["sparkNeedsResources"].toBool() &&
                    !QRegularExpression(R"(\bUSING\s+(?:JAR|FILE|ARCHIVE)\s+['"])",
                        QRegularExpression::CaseInsensitiveOption).match(statement).hasMatch())
                    fail("替换现有 Spark 函数请提供完整资源位置。");
            }
        }
        if (p.driver==K::Hive || usesTranswarpWarehouse(p.driver)) {
            if (usesTranswarpWarehouse(p.driver) && node.kind=="materializedView" && before.exists && !remove)
                fail("请从对象菜单调整物化视图的更新设置。");
            if (isSystemCatalogNode(p.driver,node)) fail("系统对象仅供查看。");
            if (replaceExternalFunction && before.creationContext["readOnlyDefinition"].toBool())
                fail(before.creationContext["readOnlyReason"].toString());
            if (!node.schema.isEmpty()) connection.database=node.schema;
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::DatabricksSql) {
            if (isSystemCatalogNode(p.driver,node)) fail("系统对象仅供查看。");
            if (!remove && before.creationContext["readOnlyDefinition"].toBool())
                fail(before.creationContext["readOnlyReason"].toString());
            if (isRoutineObject(node.kind) && node.database=="hive_metastore" && !remove)
                fail("SQL 函数和存储过程需要 Unity Catalog。");
            connection.database=node.database.isEmpty() ? connection.database : node.database;
            connection.advanced.initialSql.clear();
            if (before.exists && !remove && node.kind=="view")
                statement=databricksViewAlterSql(p,node,statement,before.sql);
        }
        if (p.driver==K::Snowflake && isSourceRelation(node.kind)) {
            if (isSystemCatalogNode(p.driver,node)) fail("系统对象仅供查看。");
            connection.database=node.database.isEmpty() ? connection.database : node.database;
            connection.advanced.initialSql.clear();
            if (before.exists && !remove) statement=snowflakeReplaceView(statement,before.sql,p.driver);
        }
        if(node.kind=="view" && before.exists && !remove)statement=viewAlterStatement(original,statement,before.sql);
        if ((original.driver==K::YugabyteDb || original.driver==K::Doltgres || usesPostgresDatabaseCatalogJdbc(original.driver) || hasGaussDatabaseNode(original.driver) || usesGaussWireCatalog(original.driver) || usesPostgresCoordinator(original.driver)) && before.exists &&
            !remove && isRoutineObject(node.kind) && pgParameterDeclarations(statement)!=pgParameterDeclarations(before.sql))
            fail("已有例程须保留参数名称、类型和模式。请新建重载后再迁移调用。");
        if (polarView || polarXView || greatSqlView || original.driver==K::CustomMySql || (greatSqlRoutine && before.exists))
            connection.advanced.initialSql.clear();
        if (p.driver == K::Dolt || original.driver==K::Doltgres || p.driver == K::TdSql || original.driver == K::GoldenDb) {
            if (isSystemCatalogNode(original.driver,node)) fail("此菜单只操作用户对象");
            connection.database = scopeDatabase(original,node).database;
            connection.advanced.initialSql.clear();
        }
        if ((original.driver==K::IvorySql || usesPostgresCoordinator(original.driver) || usesPostgresJdbcBindings(original.driver)) && !node.database.isEmpty())
            connection.database=node.database;
        if ((postgresMaterializedView || isDistributedPostgres(p.driver)) && !node.database.isEmpty())
            connection.database = node.database;
        if (isDistributedPostgres(p.driver)) {
            if (isSystemCatalogNode(p.driver,node)) fail("此菜单只操作用户对象。");
            connection.advanced.initialSql.clear();
        }
        if (hasGaussDatabaseNode(original.driver) || usesPostgresDatabaseCatalogJdbc(original.driver) || usesGaussWireCatalog(original.driver) || usesPostgresCoordinator(original.driver)) {
            if (isSystemCatalogNode(original.driver,node)) fail("此菜单只操作用户对象。");
            connection.advanced.initialSql.clear();
        }
        if (original.driver==K::GBase8a) {
            connection.database=node.database;
            connection.advanced.initialSql.clear();
            if (isSystemCatalogNode(original.driver,node)) fail("请选择用户数据库中的对象。");
        }
        if (p.driver==K::Redshift && isSourceRelation(node.kind)) {
            if (node.schema.isEmpty() || isSystemCatalogNode(p.driver,node) ||
                before.node.tableProperties.value("redshiftSubtype").toString()=="ICEBERG MATERIALIZED VIEW")
                fail("请选择当前数据库中的 Redshift 用户视图。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::Oscar && isSourceRelation(node.kind)) {
            if (node.schema.isEmpty() || isSystemCatalogNode(p.driver,node))
                fail("请选择神通用户 Schema 中的视图。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::SunDb && node.kind=="view") {
            if (isSystemCatalogNode(p.driver,node) || node.schema.isEmpty())
                fail("请选择 SUNDB 用户 Schema 中的视图。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::XuguDb && node.kind=="view") {
            if (node.schema.isEmpty() || before.creationContext["readOnlyDefinition"].toBool())
                fail("请选择虚谷用户视图。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::Exasol || p.driver==K::HsqlDb || derbyView) connection.advanced.initialSql.clear();
        if (derbyView && (node.schema.isEmpty() || isSystemCatalogNode(p.driver,node)))
            fail("请选择 Derby 用户 Schema 下的视图。");
        if (p.driver==K::HsqlDb && node.kind=="view" && (node.schema.isEmpty() || isSystemCatalogNode(p.driver,node)))
            fail("请选择 HyperSQL 用户 Schema 中的视图。");
        db=connectDatabase(connection);
        if (postgresJdbc) {
            requireGenericJdbcPostgresScope(*db,node,cancel,true);
            checked(*db,"SET search_path = pg_catalog",cancel);
            db->setJdbcSerializable(cancel);
        }
        if (p.driver==K::GBase8a && node.kind=="materializedView") {
            if (remove) {
                const auto live=readGbaseMaterializedView(*db,p,node,cancel);
                if (live.sql!=before.sql || live.node.key!=before.node.key)
                    fail("GBase 8a 物化视图已变化，请刷新目录。");
            } else verifyGbaseMaterializedScope(*db,node,cancel);
        }
        if (interSystemsView) {
            applyQuerySchema(*db,connection,node.schema,cancel);
            if (before.exists) {
                const auto live=readInterSystemsView(*db,connection,before.node,cancel);
                if (live.sql!=before.sql || live.node.key!=before.node.key ||
                    live.creationContext.value("readOnlyDefinition").toBool())
                    fail("视图已变化或由投影类管理，请重新加载。");
            }
        }
        if (p.driver==K::Ignite2) {
            applyQuerySchema(*db,p,node.schema,cancel);
            if (before.exists && readSourceDefinition(*db,p,before.node,cancel).sql!=before.sql)
                fail("Ignite 2 视图定义已变化，请重新读取。");
        }
        if (derbyView) checked(*db,"SET ISOLATION SERIALIZABLE",cancel);
        if (p.driver==K::HsqlDb && node.kind=="view") {
            applyQuerySchema(*db,connection,node.schema,cancel);
            if (before.exists && readSourceDefinition(*db,connection,before.node,cancel).sql!=before.sql)
                fail("HyperSQL 视图定义已变化，请刷新后再保存。");
        }
        if (p.driver==K::H2 && node.kind=="materializedView") {
            if (!h2MaterializedViews(db->serverVersion())) fail("当前 H2 版本不支持物化视图。");
            if (!remove && !h2WritableMaterializedViews(p,db->serverVersion()))
                fail("创建物化视图需要 H2 2.5.252 或更新版本的命名内存数据库。文件库重新打开后无法可靠恢复物化视图。");
            if (before.exists && readH2MaterializedSource(*db,p,before.node,cancel).sql!=before.sql)
                fail("H2 物化视图定义已变化，请刷新。");
        }
        if ((p.driver==K::Dremio || isTrinoFamily(p.driver)) && isSourceRelation(node.kind))
            applyQuerySchema(*db, connection, node.schema, cancel);
        if (p.driver==K::Redshift && isSourceRelation(node.kind)) {
            redshiftCurrentDatabase(*db,node.database,cancel);
            applyQuerySchema(*db,p,node.schema,cancel);
        }
        if (p.driver==K::SunDb || p.driver==K::Oscar || p.driver==K::XuguDb) applyQuerySchema(*db,p,node.schema,cancel);
        if (p.driver==K::Oscar && node.kind=="materializedView" && !oscarMaterializedCatalogAvailable(*db,cancel))
            fail("当前神通版本或账号未提供物化视图目录。");
        if (p.driver==K::Phoenix) {
            if (!phoenixGlobalSession(*db,cancel)) fail("请使用 Apache Phoenix 的全局会话操作此定义。");
            if (before.exists) {
                const auto live=readSourceDefinition(*db,connection,before.node,cancel);
                if (live.sql!=before.sql || live.creationContext.value("phoenixSequence")!=before.creationContext.value("phoenixSequence"))
                    fail("Phoenix 对象已变化，请重新读取定义。");
            }
        }
        if (p.driver==K::Exasol && node.kind=="view" && !remove) {
            const auto scope=before.exists?before.creationContext.value("exaScope").toString():node.schema;
            checked(*db,scope.isEmpty()?QString("CLOSE SCHEMA"):"OPEN SCHEMA "+quoteIdentifier(scope,p.driver),cancel);
        }
        if (p.driver==K::BigQuery) db->setQuerySchema(node.schema,cancel);
        if (hasGaussDatabaseNode(original.driver) || usesPostgresDatabaseCatalogJdbc(original.driver) || usesGaussWireCatalog(original.driver) || usesPostgresCoordinator(original.driver))
            requirePostgresJdbcDatabase(*db,node.database,cancel,original.driver);
        if (cockroachView && before.exists && !remove)
            return replaceCockroachMaterializedView(*db,connection,before,statement,cancel);
        if (postgresMaterializedView && before.exists && !remove)
            return usesGaussCatalog(p.driver) ? replaceOpenGaussMaterializedView(*db,connection,before,node,statement,cancel) :
                replacePostgresMaterializedView(*db,original,before,node,statement,cancel);
        if (p.driver == K::Dolt) prepareDoltWrite(*db,connection.database,cancel);
        if (original.driver==K::Doltgres) prepareDoltgresWrite(*db,connection.database,cancel);
        if (original.driver == K::GoldenDb && isSystemCatalogNode(original.driver,node))
            fail("此菜单只操作 GoldenDB 用户对象。");
        if (goldenMaterialized && !goldenDbMaterializedViewsAvailable(*db,cancel))
            fail("当前 GoldenDB 租户或账号未提供物化视图目录。");
        const bool replaceGreatSql = greatSqlRoutine && before.exists && !remove &&
            QVersionNumber::fromString(db->serverVersion()) >= QVersionNumber(8,0,32);
        if (replaceGreatSql) statement = createMode(statement,p.driver,true);
        if (greatSqlView) {
            if (!greatSqlMaterializedViewsAvailable(*db,cancel))
                fail("当前 GreatSQL 版本或账号无法访问原生物化视图目录。");
            checked(*db,"SET SESSION sql_mode='ORACLE'",cancel);
        }
        if (polarXView && !before.exists) {
            const auto database = node.database.isEmpty() ? p.database : node.database;
            const auto relations = db->execute("SHOW FULL TABLES FROM " + quoteIdentifier(database,p.driver),
                                               {10000,8*1024*1024,4096},cancel);
            if (relations.cancelled || cancel->load()) fail("已停止");
            if (!relations.error.isEmpty()) fail(relations.error);
            if (relations.truncated || relations.cellTruncated) fail("目录不完整，无法确认名称可用。");
            for (const auto& row : relations.rows) {
                const auto name = row.value(0).toString();
                if (name.compare(node.object,Qt::CaseInsensitive)==0 ||
                    name.compare(node.object+"_Materialized",Qt::CaseInsensitive)==0)
                    fail("物化视图名称或其定义视图已存在，请使用其他名称。");
            }
        }
        if (polarView && !polarDbMySqlMaterializedViewsAvailable(*db,cancel))
            fail("当前 PolarDB MySQL 内核版本未提供物化视图。");
        if (heatWaveView && !mysqlHeatWaveAvailable(*db,cancel))
            fail("物化视图编辑需要启用 HeatWave 的 MySQL 9.5 或更高版本。");
        if (oceanBaseView && !oceanBaseMySqlMaterializedViewsAvailable(*db,cancel))
            fail("当前 OceanBase 版本或账号未提供物化视图目录。");
        if(original.driver==K::IvorySql && isRoutineObject(node.kind) && !remove){const auto found=target(statement.toUtf8(),K::PostgreSQL);auto bytes=statement.toUtf8();bytes.replace(found.begin,found.end-found.begin,qualified(original,node).toUtf8());statement=QString::fromUtf8(bytes);}
        const auto transact=[&](TransactionAction action,const Cancellation& token){
            if (hasGaussDatabaseNode(original.driver)) return gaussTransaction(*db,action,token);
            const auto r=db->transaction(action,token);if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
        };
        if(original.driver==K::CockroachDb)checked(*db,"SET autocommit_before_ddl=false",cancel);
        const bool gaussRoutineWrite=hasGaussDatabaseNode(original.driver) && isRoutineObject(node.kind) && !remove;
        if(p.driver==K::SQLite){checked(*db,"BEGIN IMMEDIATE",cancel);transaction=true;}
        else if((p.driver==K::Oscar && isSourceRelation(node.kind)) || (usesNativePostgres(p.driver) && original.driver!=K::YugabyteDb && !cockroachView && !gaussRoutineWrite) || p.driver==K::SQLServer ||
                ((node.kind=="view" || (node.kind=="materializedView" && (usesRenamedPostgresCatalog(p.driver)))) && (usesPostgresCompatibleSql(p.driver) || p.driver==K::DuckDb || p.driver==K::Db2 ||
                    p.driver==K::Firebird || p.driver==K::SunDb || p.driver==K::Derby) && original.driver!=K::YugabyteDb)) {
            transact(TransactionAction::Begin,cancel);transaction=true;
        }
        if (derbyView) {
            const auto context=before.exists ? before.creationContext.value("derbyCompileSchema").toString() : node.schema;
            if (context.isEmpty() && !remove) fail("Derby 视图缺少原编译 Schema。");
            if (!context.isEmpty()) applyQuerySchema(*db,p,context,cancel);
            if (before.exists && !remove) grants=derbyViewGrants(*db,p,before.node,cancel);
        }
        if (p.driver==K::IvorySql && node.kind=="view" && before.exists && !remove) {
            const auto mode=before.creationContext.value("ivoryForceViewMode").toString("normal");
            if (!QStringList{"normal","lowercase","interchange"}.contains(mode))
                fail("请重新读取 IvorySQL 视图的创建模式。");
            checked(*db,"SET LOCAL ivorysql.identifier_case_switch = "+mode,cancel);
        }
        const bool sqlServerViewEdit=p.driver==K::SQLServer && node.kind=="view" && before.exists && !remove;
        const auto replay=before.creationContext.value("sqlServerViewIndexes").toArray();
        if (sqlServerViewEdit && !replay.isEmpty()) {
            checked(*db,"SET LOCK_TIMEOUT 5000",cancel);
            checked(*db,"SET ANSI_NULLS, ANSI_PADDING, ANSI_WARNINGS, ARITHABORT, CONCAT_NULL_YIELDS_NULL, QUOTED_IDENTIFIER ON",cancel);
            checked(*db,"SET NUMERIC_ROUNDABORT OFF",cancel);
            checked(*db,"SELECT TOP (1) 1 FROM " + viewQualifiedName(p,node) +
                " WITH (NOEXPAND,TABLOCKX,HOLDLOCK)",cancel,{1,4096,512});
        }
        if (before.exists) {
            const auto fresh = readSourceDefinition(*db, original, before.node, cancel);
            if (!remove && node.kind == "view" && p.driver == K::SQLServer &&
                fresh.creationContext["readOnlyDefinition"].toBool())
                fail(fresh.creationContext["readOnlyReason"].toString());
            if (fresh.sql != before.sql || fresh.sqlMode != before.sqlMode || fresh.creationContext != before.creationContext ||
                (postgresJdbc && fresh.node.detail!=before.node.detail))
                fail("对象已被其他会话修改，请重新读取后核对");
        }
        if(before.exists && !remove && (isRoutineObject(node.kind) || node.kind=="view")) {
            if(p.driver==K::SQLServer) {
                checked(*db,QString("SET ANSI_NULLS ")+(before.creationContext["ansiNulls"].toBool()?"ON":"OFF"),cancel);
                checked(*db,QString("SET QUOTED_IDENTIFIER ")+(before.creationContext["quotedIdentifier"].toBool()?"ON":"OFF"),cancel);
            }
            if(mysql(p.driver) && !before.creationContext["database collation"].toString().isEmpty()) {
                const auto current=checked(*db,"SELECT DEFAULT_COLLATION_NAME FROM information_schema.SCHEMATA WHERE SCHEMA_NAME="+literal(node.database.isEmpty()?p.database:node.database,p.driver),cancel,{2,4096,1024});
                if(current.truncated || current.cellTruncated || current.rows.size()!=1 || current.rows[0][0].toString()!=before.creationContext["database collation"].toString())
                    fail("数据库默认排序规则已变化，删除重建可能改变参数类型；请先通过专用迁移 SQL 保留原参数字符集和排序规则");
            }
            if(mysql(p.driver) && !before.creationContext["collation_connection"].toString().isEmpty())
                checked(*db,"SET SESSION collation_connection="+literal(before.creationContext["collation_connection"].toString(),p.driver),cancel);
        }
        QStringList priorOids;if(quesail::usesNativePostgres(p.driver) && isRoutineObject(node.kind))priorOids=pgOids(*db,(usesRenamedPostgresCatalog(original.driver) || original.driver==K::HighGo) ? original : p,node,cancel);
        if (postgresJdbc && !remove) {
            checked(*db,"SET LOCAL search_path = pg_catalog, "+quoteIdentifier(node.schema,p.driver),cancel);
        }
        QStringList triggers;if(p.driver==K::SQLite && before.exists && !remove){auto list=checked(*db,"SELECT sql FROM "+quoteIdentifier(node.schema.isEmpty()?QString("main"):node.schema,p.driver)+".sqlite_schema WHERE type='trigger' AND tbl_name="+literal(node.object,p.driver)+" AND sql IS NOT NULL ORDER BY name",cancel,{4096,4*1024*1024,1048576});if(list.truncated || list.cellTruncated)fail("视图触发器超过完整读取上限，已取消修改");for(auto row:list.rows)triggers<<row[0].toString();}
        if(mysql(p.driver) && before.exists && isRoutineObject(node.kind) && !remove){try{grants=mysqlGrants(*db,p,node,cancel,original.driver==K::GBase8a);}catch(const std::exception& e){fail("无法完整读取例程授权，已取消重建以保留原授权："+QString::fromUtf8(e.what()));}checked(*db,"SET SESSION sql_mode="+literal(before.sqlMode,p.driver),cancel);}
        if(node.kind=="trigger" && before.exists && !remove){restoreMysqlTriggerContext(*db,before,cancel);statement=mysqlTriggerRecreateSql(statement,p,before.creationContext);}
        if (replaceTdSqlView || replaceExternalFunction) {
            auto stage = node;
            stage.object = "quesail_view_" + QUuid::createUuid().toString(QUuid::Id128);
            stage.name = stage.object;
            const auto staged=rewriteSourceTarget(statement,p,stage);
            if (p.driver==K::Impala && node.kind=="function") stage=impalaFunctionIdentity(stage,staged);
            checked(*db,staged,cancel);
            stagedViewDrop = sourceDropSql(p,stage);
            checked(*db,stagedViewDrop,cancel);
            stagedViewDrop.clear();
            const auto fresh = readSourceDefinition(*db,original,before.node,cancel);
            if (fresh.sql != before.sql || fresh.creationContext != before.creationContext)
                fail("对象在验证新定义期间发生变化，请重新读取后再保存。");
        }
        if (p.driver==K::Oscar && before.exists) {
            const auto live=readOscarView(*db,p,before.node,cancel);
            if (live.sql!=before.sql || live.creationContext!=before.creationContext || live.node.key!=before.node.key)
                fail("神通视图已变化，请刷新后重试。");
        }
        if (p.driver==K::SunDb && before.exists) {
            const auto live=readSunDbView(*db,p,before.node,cancel);
            if (live.sql!=before.sql || live.creationContext!=before.creationContext)
                fail("SUNDB 视图已变化，请刷新后重新编辑。");
        }
        if (p.driver==K::Redshift && isSourceRelation(node.kind) && before.exists) {
            const auto live=readRedshiftView(*db,p,before.node,cancel);
            if (live.sql!=before.sql || live.node.key!=before.node.key ||
                live.node.tableProperties.value("redshiftSubtype")!=before.node.tableProperties.value("redshiftSubtype") ||
                live.node.tableProperties.value("redshiftOwner")!=before.node.tableProperties.value("redshiftOwner"))
                fail("Redshift 视图已变化，请刷新后重试。");
        }
        if ((p.driver==K::Dremio || (p.driver==K::XuguDb && node.kind=="view")) && before.exists) {
            const auto live=readSourceDefinition(*db,p,before.node,cancel);
            if (live.sql!=before.sql || live.creationContext!=before.creationContext)
                fail("对象定义已变化，请刷新后重试。");
        }
        ddlAttempted=true;
        if(remove || (before.exists && (derbyView || replaceTdSqlView || replaceExternalFunction || p.driver==K::SQLite || (mysql(p.driver) && !replaceGreatSql && (isRoutineObject(node.kind) || node.kind=="trigger"))))){checked(*db,sourceDropSql(original,before.node),cancel);dropped=true;}
        if(!remove){
            checked(*db,statement,cancel);created=true;
            if (p.driver==K::Oscar) {
                const auto verified=readOscarView(*db,p,node,cancel);
                if (before.exists && verified.creationContext.value("oscarViewGrants")!=
                        before.creationContext.value("oscarViewGrants"))
                    fail("神通视图替换会改变现有授权，本次修改已取消。");
            }
            if (p.driver==K::SunDb) {
                const auto verified=readSunDbView(*db,p,node,cancel);
                if (!verified.creationContext.value("sunDbViewCompiled").toBool())
                    fail("SUNDB 视图编译失败，本次修改已取消。");
                if (before.exists && verified.creationContext.value("sunDbViewGrants")!=
                        before.creationContext.value("sunDbViewGrants"))
                    fail("SUNDB 视图替换会改变现有授权，本次修改已取消。");
            }
            if (sqlServerViewEdit && !replay.isEmpty()) {
                for (const auto& index : replay) checked(*db,index.toString(),cancel);
                const auto verified=readSourceDefinition(*db,original,node,cancel);
                if (verified.creationContext.value("sqlServerViewIndexes").toArray()!=replay ||
                    verified.creationContext.value("sqlServerViewId")!=before.creationContext.value("sqlServerViewId"))
                    fail("无法确认索引和文件组完整保留，已取消修改。");
            }
            for(auto trigger:triggers)checked(*db,trigger,cancel);
            for(auto grant:grants)checked(*db,grant,cancel);
        }
        auto actualNode=node;
        if (derbyView && !remove) actualNode.key.clear();
        if (postgresJdbc && !remove) checked(*db,"SET LOCAL search_path = pg_catalog",cancel);
        if(quesail::usesNativePostgres(p.driver) && isRoutineObject(node.kind) && !remove){auto current=pgOids(*db,(usesRenamedPostgresCatalog(original.driver) || original.driver==K::HighGo) ? original : p,node,cancel);if(before.exists && current!=priorOids)fail(original.driver==K::YugabyteDb?"例程重载目录在保存期间发生变化，请重新读取核对。":"已有例程的参数签名发生变化，请新建重载；本次修改已回滚");if(before.exists)actualNode=before.node;else{for(auto oid:current)if(!priorOids.contains(oid))actualNode.key=oid;if(actualNode.key.isEmpty())fail("未能唯一确认新建例程");if(original.driver==K::Doltgres){auto args=actualNode;args.kind="parameters";const auto r=loadCatalog(*db,original,args,cancel);if(!r.error.isEmpty() || r.truncated || r.cancelled)fail("未能完整读取新建例程参数签名："+r.error);actualNode.detail=routineInputTypeSignature(r.nodes);}else{auto r=checked(*db,"SELECT "+PostgresCatalogNames((usesRenamedPostgresCatalog(original.driver)) ? original.driver : p.driver)
    .object("get_function_identity_arguments")+"("+actualNode.key+")",cancel);actualNode.detail=r.rows[0][0].toString();}}}
        if (!remove && p.driver==K::ArgoDb && node.kind=="materializedView")
            actualNode.tableProperties["argoMaterializedV2"]=!statement.startsWith("CREATE MATERIALIZED VIEW",Qt::CaseInsensitive);
        if (postgresJdbc && !remove) {
            const auto saved=readSourceDefinition(*db,original,actualNode,cancel);
            if (before.exists && saved.node.detail!=before.node.detail)
                fail("例程定义的参数签名发生变化，请新建重载。");
        }
        if(transaction){commitAttempted=true;transact(TransactionAction::Commit,cancel);transaction=false;}out.applied=true;out.deleted=remove;out.definition.node=actualNode;out.definition.exists=!remove;
        if(!remove && p.driver==K::Impala && actualNode.kind=="function")
            actualNode=impalaFunctionIdentity(actualNode,statement);
        if(!remove){try{out.definition=readSourceDefinition(*db,original,actualNode,cancel);if(usesOracleSql(p.driver))out.warning=oracleCompilationNotice(*db,original,node,cancel);}catch(const std::exception& e){out.refreshError=QString::fromUtf8(e.what());out.definition.sql=statement;}}
    }catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=cancel->load();if(transaction && db){try{if (hasGaussDatabaseNode(original.driver)) gaussTransaction(*db,TransactionAction::Rollback,cancellation());else {auto rollback=db->transaction(TransactionAction::Rollback,cancellation());if(rollback.cancelled || !rollback.error.isEmpty())fail("回滚失败");}out.rolledBack=!commitAttempted;out.partial=commitAttempted;}catch(...){db.reset();out.rolledBack=!commitAttempted;out.partial=commitAttempted;}}
        if(dropped && !transaction && !out.rolledBack && before.exists && !remove && mysql(p.driver)){try{if(!db || !db->healthy())db=connectDatabase(connection);checked(*db,"SET SESSION sql_mode="+literal(before.sqlMode,p.driver),cancellation());if(created)checked(*db,sourceDropSql(p,node),cancellation());if(node.kind=="trigger")restoreMysqlTriggerContext(*db,before,cancellation());checked(*db,node.kind=="trigger"?mysqlTriggerRecreateSql(before.sql,p,before.creationContext):before.sql,cancellation());for(auto grant:grants)checked(*db,grant,cancellation());out.restored=true;}catch(const std::exception& restore){out.warning="恢复原对象失败："+QString::fromUtf8(restore.what());out.partial=true;}}
        else if (dropped && replaceExternalFunction) {
            try {
                if (!db || !db->healthy()) db=connectDatabase(connection);
                if (created) checked(*db,sourceDropSql(p,before.node),cancellation());
                checked(*db,before.sql,cancellation());
                out.restored=true;
            } catch (const std::exception& restore) {
                out.warning="恢复原函数注册失败："+QString::fromUtf8(restore.what());
                out.partial=true;
            }
        }
        else out.partial=!out.rolledBack && (commitAttempted || dropped || ((original.driver==K::YugabyteDb || original.driver==K::GreatSql || hasGaussDatabaseNode(original.driver)) && created) || (ddlAttempted && !transaction && (cancel->load() || (db && !db->healthy()))));
        if (!stagedViewDrop.isEmpty()) {
            try {
                if (!db || !db->healthy()) db = connectDatabase(connection);
                checked(*db,stagedViewDrop,cancellation());
            } catch (const std::exception&) {
                out.partial = true;
                out.warning += "无法清理用于验证定义的临时视图。请检查：" + stagedViewDrop;
            }
        }
        if(ddlAttempted && !transaction && isSourceRelation(node.kind) && before.exists && !remove && !out.rolledBack && !out.restored) {
            try {
                if(!db || !db->healthy())db=connectDatabase(connection);
                const auto fresh=readSourceDefinition(*db,original,node,cancellation());
                if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext || fresh.sqlMode!=before.sqlMode){out.partial=true;out.definition=fresh;out.warning="服务器定义已变化，请重新读取并核对草稿。";}
            }catch(...){out.partial=true;out.warning="未能重新确认服务器视图定义，原定义草稿已保留，请重新读取核对。";}
        }
        if(ddlAttempted && !transaction && usesOracleSql(p.driver) && !remove && db)try{if(!db->healthy())db=connectDatabase(connection);const auto fresh=readSourceDefinition(*db,original,node,cancellation());if(!before.exists || fresh.sql!=before.sql || fresh.creationContext!=before.creationContext){out.partial=true;out.definition=fresh;out.warning=oracleCompilationNotice(*db,original,node,cancellation());}}catch(...){}
    }return out;
}
}
