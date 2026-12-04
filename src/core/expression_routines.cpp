#include "navidog/expression_routines.hpp"
#include "navidog/database_sql.hpp"
#include <QFile>
#include <QJsonArray>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUuid>
#include <stdexcept>

namespace navidog {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
QString lit(QString s){if(s.contains(QChar(0)))fail("对象标识符无效");return "'"+s.replace("'","''")+"'";}
QString quote(const QString& s,K k){if(s.isEmpty() || s.contains(QChar(0)) || s.size()>1024)fail("对象标识符无效");return quoteIdentifier(s,k);}
QString qualified(const ConnectionProfile& p,const CatalogNode& n) {
    return p.driver==K::ClickHouse?quote(n.object,p.driver):
        quote(n.schema,p.driver)+"."+quote(n.object,p.driver);
}
QueryResult run(Database& db,const QString& sql,const Cancellation& c,int rows=1000) {
    if(c->load())fail("操作已停止");
    auto r=db.executeDefinition(sql,{rows,4*1024*1024,1024*1024},c);
    if(r.cancelled)fail("操作已停止");
    if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("函数定义或目录超过完整读取上限");
    return r;
}
struct Header {QString name,schema;int begin=0,end=0,operationEnd=0;};
struct Tokens {
    QByteArray bytes;QVector<sql::Token> values;
    Tokens(const QString& text,K k):bytes(text.toUtf8()) {
        const auto r=sql::lex(bytes.toStdString(),scriptDialect(k));
        if(!r.diagnostics.empty())fail(QString::fromStdString(r.diagnostics.front().message));
        for(auto t:r.tokens)if(t.kind!=sql::TokenKind::Comment)values<<t;
    }
    QString text(int i)const{return i<0 || i>=values.size()?QString{}:QString::fromUtf8(bytes.mid(values[i].begin,values[i].end-values[i].begin));}
    bool word(int i,const char* s)const{return i>=0 && i<values.size() && values[i].kind==sql::TokenKind::Word && text(i).compare(QLatin1String(s),Qt::CaseInsensitive)==0;}
    QString name(int i)const {
        if(i<0 || i>=values.size())fail("函数名称不完整");
        auto s=text(i);
        if(values[i].kind==sql::TokenKind::Identifier){const auto q=s.left(1);return s.mid(1,s.size()-2).replace(q+q,q);}
        if(values[i].kind!=sql::TokenKind::Word)fail("函数名称无效");
        return s;
    }
};
Header header(const Tokens& t,K k) {
    if(!t.word(0,"CREATE"))fail("函数编辑器需要完整的 CREATE 定义");
    int i=1;if(t.word(i,"OR") && t.word(i+1,"REPLACE"))i+=2;
    Header h;h.operationEnd=t.values.value(i-1).end;
    if(t.word(i,"TEMP") || t.word(i,"TEMPORARY"))fail("临时宏属于查询会话，请在查询标签内管理");
    if(!t.word(i,"FUNCTION") && !(k==K::DuckDb && t.word(i,"MACRO")))fail("此编辑器只保存 SQL 函数或宏");
    ++i;
    if(t.word(i,"IF"))fail("对象设计请使用 CREATE；不要使用 IF NOT EXISTS");
    h.begin=t.values.value(i).begin;h.name=t.name(i);h.end=t.values[i].end;
    if(t.text(i+1)=="."){h.schema=h.name;h.name=t.name(i+2);h.end=t.values[i+2].end;}
    if(k==K::ClickHouse && !h.schema.isEmpty())fail("ClickHouse SQL 函数为服务器级对象，不使用数据库前缀");
    return h;
}
QString validatedSql(const QString& input,const ConnectionProfile& p,const CatalogNode& n,bool replace) {
    if(input.contains(QChar(0)) || input.toUtf8().size()>4*1024*1024)fail("函数定义无效或超过 4 MB");
    const Tokens t(input,p.driver);const auto h=header(t,p.driver);
    if(h.name.compare(n.object,p.driver==K::DuckDb?Qt::CaseInsensitive:Qt::CaseSensitive)!=0 ||
       (!h.schema.isEmpty() && h.schema.compare(n.schema,Qt::CaseInsensitive)!=0))fail("定义中的对象名称或 Schema 与当前函数不一致");
    std::string error;
    if(!sql::isSingleStatement(t.bytes.toStdString(),scriptDialect(p.driver),error))fail(QString::fromStdString(error));
    auto bytes=t.bytes;bytes.replace(h.begin,h.end-h.begin,qualified(p,n).toUtf8());
    bytes.replace(0,h.operationEnd,replace?"CREATE OR REPLACE":"CREATE");
    return QString::fromUtf8(bytes).trimmed();
}
void addParameter(SourceDefinition& d,const QString& name,const QString& type) {
    auto n=d.node;n.kind="parameter";n.name=name;n.detail="IN "+type;n.expandable=false;d.parameters<<n;
}
// DuckDB's public function catalog omits defaults and complete overload headers.
// Export a metadata-only copy in an isolated session to obtain lossless macro DDL.
// Original table data is never copied or exported.
QString duckMacroSql(const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c) {
    auto db=connectDatabase(p);
    const auto catalog=run(*db,"SELECT current_database()",c,1).rows.value(0).value(0).toString();
    if(catalog.isEmpty())fail("未能确认 DuckDB 数据库");
    QTemporaryDir directory;if(!directory.isValid())fail("无法创建临时宏定义目录");
    const auto copy="navidog_macro_"+QUuid::createUuid().toString(QUuid::Id128);
    run(*db,"ATTACH ':memory:' AS "+quote(copy,K::DuckDb),c);
    run(*db,"COPY FROM DATABASE "+quote(catalog,K::DuckDb)+" TO "+quote(copy,K::DuckDb)+" (SCHEMA)",c);
    run(*db,"USE "+quote(copy,K::DuckDb),c);
    run(*db,"EXPORT DATABASE "+lit(directory.filePath("schema")),c);
    QFile file(directory.filePath("schema/schema.sql"));
    if(!file.open(QIODevice::ReadOnly) || file.size()>4*1024*1024)fail("宏定义目录超过完整读取上限");
    const auto bytes=file.readAll();
    const auto spans=sql::splitStatements(bytes.toStdString(),sql::Dialect::PostgreSQL);
    QString result;
    for(const auto span:spans) {
        if(c->load())fail("操作已停止");
        const auto text=QString::fromUtf8(bytes.mid(span.begin,span.end-span.begin));
        try {
            const Tokens t(text,K::DuckDb);const auto h=header(t,K::DuckDb);
            const auto schema=h.schema.isEmpty()?QString("main"):h.schema;
            if(h.name.compare(n.object,Qt::CaseInsensitive)==0 && schema.compare(n.schema,Qt::CaseInsensitive)==0) {
                if(!result.isEmpty())fail("宏定义身份不唯一");
                result=rewriteExpressionRoutine(text,p,n);
            }
        }catch(const std::exception& e) {
            // Other schema objects are not macros and do not have a function header.
            if(text.trimmed().startsWith("CREATE MACRO",Qt::CaseInsensitive) && QString::fromUtf8(e.what()).contains("不唯一"))throw;
        }
    }
    if(result.isEmpty())fail("未能完整读取宏定义");
    return result.trimmed();
}
} // namespace
bool usesExpressionRoutines(K k){return k==K::DuckDb || k==K::ClickHouse;}
CatalogResult loadExpressionRoutines(Database& db,const ConnectionProfile& p,const CatalogNode& folder,const Cancellation& c) {
    CatalogResult out;
    if(folder.kind=="procedure" || folder.kind=="procedures")return out;
    if(folder.kind=="function"){auto n=folder;n.kind="parameters";n.name="参数";out.nodes<<n;return out;}
    if(folder.kind=="parameters"){auto n=folder;n.kind="function";out.nodes=readExpressionRoutine(db,p,n,c).parameters;return out;}
    const auto sql=p.driver==K::ClickHouse?
        QString("SELECT name,'SQLUserDefined','' FROM system.functions WHERE origin='SQLUserDefined' ORDER BY name"):
        "SELECT DISTINCT function_name,function_type,comment FROM duckdb_functions() WHERE database_name=current_database() AND schema_name="+
            lit(folder.schema)+" AND NOT internal AND function_type IN ('macro','table_macro') ORDER BY function_name";
    const auto rows=run(db,sql,c);
    for(const auto& row:rows.rows) {
        auto n=folder;n.kind="function";n.name=n.object=row.value(0).toString();n.key.clear();
        n.detail=row.value(1).toString();n.comment=row.value(2).toString();n.expandable=true;
        if(p.driver==K::ClickHouse)n.schema.clear();
        out.nodes<<n;
    }
    return out;
}
QString expressionRoutineTemplate(const ConnectionProfile& p,const CatalogNode& n) {
    return p.driver==K::ClickHouse?"CREATE FUNCTION "+qualified(p,n)+" AS (p_value) -> p_value;":
        "CREATE MACRO "+qualified(p,n)+"(p_value) AS p_value;";
}
QString expressionRoutineDropSql(const ConnectionProfile& p,const CatalogNode& n) {
    return QString(p.driver==K::DuckDb && n.detail=="table_macro"?"DROP MACRO TABLE ":"DROP FUNCTION ")+qualified(p,n);
}
QString rewriteExpressionRoutine(const QString& text,const ConnectionProfile& p,const CatalogNode& n) {
    const Tokens t(text,p.driver);const auto h=header(t,p.driver);auto bytes=t.bytes;
    bytes.replace(h.begin,h.end-h.begin,qualified(p,n).toUtf8());return QString::fromUtf8(bytes);
}
SourceDefinition readExpressionRoutine(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c) {
    SourceDefinition d;d.node=n;d.exists=true;
    if(p.driver==K::ClickHouse) {
        const auto rows=run(db,"SELECT create_query FROM system.functions WHERE origin='SQLUserDefined' AND name="+lit(n.object),c,2);
        if(rows.rows.size()!=1)fail("SQL 函数不存在或身份不唯一");
        d.sql=rows.rows[0][0].toString();d.creationContext={{"language","SQL"},{"scope","服务器"}};
        const Tokens t(d.sql,p.driver);bool args=false;
        for(int i=0;i<t.values.size();++i) {
            if(t.word(i,"AS")){if(t.text(i+1)=="("){args=true;++i;continue;}if(i+2<t.values.size()){addParameter(d,t.name(i+1),"表达式");break;}}
            if(args && t.text(i)==")")break;
            if(args && t.text(i)!=",")addParameter(d,t.name(i),"表达式");
        }
    } else {
        const auto rows=run(db,"SELECT function_type,CAST(parameters AS VARCHAR),comment FROM duckdb_functions() WHERE "
            "database_name=current_database() AND schema_name="+lit(n.schema)+" AND function_name="+lit(n.object)+
            " AND NOT internal AND function_type IN ('macro','table_macro')",c);
        if(rows.rows.isEmpty())fail("宏不存在");
        d.node.detail=rows.rows[0][0].toString();d.sql=duckMacroSql(p,n,c);
        d.creationContext={{"language","SQL MACRO"},{"comment",rows.rows[0][2].toString()},
            {"tableMacro",d.node.detail=="table_macro"},{"overloads",int(rows.rows.size())}};
        // Parameter names are queried individually so list values are not parsed as SQL text.
        const auto args=run(db,"SELECT DISTINCT unnest(parameters) FROM duckdb_functions() WHERE database_name=current_database() "
            "AND schema_name="+lit(n.schema)+" AND function_name="+lit(n.object)+" AND NOT internal",c);
        for(const auto& row:args.rows)addParameter(d,row[0].toString(),"宏参数；类型和默认值见完整定义");
    }
    if(d.sql.trimmed().isEmpty())fail("服务器未返回完整函数定义");
    return d;
}
SourceDesignResult applyExpressionRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& requested,
                                         const QString& input,bool remove,const Cancellation& c) {
    SourceDesignResult out;out.definition=before;std::unique_ptr<Database> db;bool transaction=false,attempted=false,committing=false;
    try {
        if(p.readOnly || p.http.enabled)fail("函数修改需要可写的直连或 SSH 连接");
        if(remove && !before.exists)fail("函数尚未创建");
        auto n=requested;if(p.driver==K::ClickHouse)n.schema.clear();
        const auto sql=remove?QString{}:validatedSql(input,p,n,before.exists);
        db=connectDatabase(p);
        if(p.driver==K::DuckDb){run(*db,"BEGIN TRANSACTION",c);transaction=true;}
        if(before.exists) {
            const auto fresh=readExpressionRoutine(*db,p,before.node,c);
            if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)fail("函数已被其他会话修改，请重新读取后核对");
        }
        attempted=true;
        run(*db,remove?expressionRoutineDropSql(p,before.node):sql,c);
        if(!remove && before.exists && p.driver==K::DuckDb && !before.creationContext["comment"].toString().isEmpty())
            run(*db,QString(before.creationContext["tableMacro"].toBool()?"COMMENT ON MACRO TABLE ":"COMMENT ON MACRO ")+qualified(p,n)+" IS "+lit(before.creationContext["comment"].toString()),c);
        if(transaction){committing=true;run(*db,"COMMIT",c);transaction=false;}
        out.applied=true;out.deleted=remove;out.definition.node=n;out.definition.exists=!remove;
        if(!remove) {
            try{out.definition=readExpressionRoutine(*db,p,n,c);}
            catch(const std::exception& e){out.refreshError=QString::fromUtf8(e.what());out.definition.sql=sql;}
        }
    }catch(const std::exception& e) {
        out.error=QString::fromUtf8(e.what());out.cancelled=c->load();
        if(transaction && db)try{run(*db,"ROLLBACK",cancellation());out.rolledBack=!committing;out.partial=committing;}catch(...){out.partial=true;}
        else out.partial=attempted && (c->load() || (db && !db->healthy()));
    }
    return out;
}
} // namespace navidog
