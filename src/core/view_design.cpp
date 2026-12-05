#include "navidog/view_design.hpp"
#include "navidog/database_sql.hpp"
#include <stdexcept>

namespace navidog {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
struct Clause {int begin,end;QString text;};
// ALTER VIEW in Doris/StarRocks preserves view-level comments/security. Those
// CREATE-only clauses must be unchanged and omitted from ALTER, while column
// comments remain inside the column list.
QVector<Clause> preservedClauses(const QByteArray& bytes,K kind) {
    const auto lexed=sql::lex(bytes.toStdString(),scriptDialect(kind));
    if(!lexed.diagnostics.empty())fail("视图定义包含词法错误");
    QVector<sql::Token> ts;for(auto t:lexed.tokens)if(t.kind!=sql::TokenKind::Comment)ts<<t;
    auto word=[&](int i){return QString::fromUtf8(bytes.mid(ts[i].begin,ts[i].end-ts[i].begin));};
    QVector<Clause> out;int depth=0;bool view=false;
    for(int i=0;i<ts.size();++i){
        const auto w=word(i).toUpper();
        if(ts[i].kind==sql::TokenKind::Word && w=="VIEW"){view=true;continue;}
        if(!view)continue;
        if(w=="(")++depth;else if(w==")")--depth;
        if(depth || ts[i].kind!=sql::TokenKind::Word)continue;
        if(w=="AS")break;
        if(w=="COMMENT" || w=="SECURITY"){
            if(i+1>=ts.size())fail("视图选项不完整");
            const auto value=word(i+1);
            if((w=="COMMENT" && ts[i+1].kind!=sql::TokenKind::String) ||
               (w=="SECURITY" && !QStringList{"NONE","INVOKER","DEFINER"}.contains(value.toUpper())))
                fail("无法保留此视图选项，请使用专用 SQL 修改");
            out<<Clause{int(ts[i].begin),int(ts[i+1].end),w+" "+(w=="SECURITY"?value.toUpper():value)};++i;
        }
    }
    return out;
}
}
DatabaseKind viewSqlKind(DatabaseKind k) {
    switch(k){
    case K::CustomMySql:case K::Dolt:case K::GreatSql:case K::GoldenDb:
    case K::TdSql:case K::PolarDbX:case K::PolarDbXStandard:return K::MySQL;
    case K::CustomPostgres:case K::Doltgres:case K::Cloudberry:case K::OpenTenBase:
    case K::HighGo:case K::Vastbase:case K::GBase8c:case K::IvorySql:case K::MogDb:return K::PostgreSQL;
    case K::SelectDb:return K::Doris;
    default:return k;
    }
}
bool supportsViewDesign(DatabaseKind driver) {
    const auto k=viewSqlKind(driver);
    return k==K::SQLite || isMySqlFamily(k) || usesPostgresCompatibleSql(k) || usesOracleSql(k) ||
        k==K::SQLServer || k==K::H2 || k==K::DuckDb || k==K::Db2 || k==K::Dameng ||
        k==K::ClickHouse || k==K::Doris || k==K::StarRocks || isTrinoFamily(k) || k==K::Databend;
}
QString viewQualifiedName(const ConnectionProfile& p,const CatalogNode& n) {
    const auto k=viewSqlKind(p.driver);QStringList parts;
    if(isMySqlFamily(k) || isAnalyticalMySql(k) || k==K::ClickHouse || k==K::Databend)
        parts<< (n.database.isEmpty()?p.database:n.database);
    else {
        if(isTrinoFamily(k))parts<<(n.database.isEmpty()?p.database:n.database);
        else if(k==K::DuckDb && !n.database.isEmpty() && n.database!=p.database)parts<<n.database;
        parts<<n.schema;
    }
    parts<<n.object;QStringList quoted;
    for(const auto& part:parts)if(!part.isEmpty())quoted<<quoteIdentifier(part,k);
    return quoted.join('.');
}
QString viewAlterStatement(const ConnectionProfile& p,const QString& definition,const QString& baseline) {
    const auto k=viewSqlKind(p.driver);
    if(k!=K::Doris && k!=K::StarRocks)return definition;
    auto bytes=definition.toUtf8();const auto clauses=preservedClauses(bytes,k);
    const auto prior=preservedClauses(baseline.toUtf8(),k);
    QStringList a,b;for(auto c:clauses)a<<c.text;for(auto c:prior)b<<c.text;
    if(a!=b)fail("修改视图定义时需保留原视图注释和 SECURITY 选项；请使用专用 SQL 单独修改这些选项");
    for(int i=clauses.size()-1;i>=0;--i)bytes.remove(clauses[i].begin,clauses[i].end-clauses[i].begin);
    const auto parsed=sql::lex(bytes.toStdString(),scriptDialect(k));
    QVector<sql::Token> ts;for(auto t:parsed.tokens)if(t.kind!=sql::TokenKind::Comment)ts<<t;
    if(ts.size()<2)fail("视图定义不完整");
    auto word=[&](int i){return bytes.mid(ts[i].begin,ts[i].end-ts[i].begin).toUpper();};
    int end=ts[0].end;
    if(ts.size()>3 && word(1)=="OR" && word(2)=="REPLACE")end=ts[2].end;
    bytes.replace(ts[0].begin,end-ts[0].begin,"ALTER");
    return QString::fromUtf8(bytes);
}
bool supportsMaterializedViewRefresh(DatabaseKind k) {
    return k==K::PostgreSQL || k==K::PolarDbPostgres || k==K::TimescaleDb || k==K::Oracle ||
        k==K::Trino || k==K::OpenGauss;
}
QString materializedViewRefreshSql(const ConnectionProfile& p,const CatalogNode& n) {
    if(n.kind!="materializedView" || !supportsMaterializedViewRefresh(p.driver))fail("此对象不支持刷新物化视图数据");
    if(n.object.isEmpty() || n.schema.isEmpty() || n.object.contains(QChar(0)) || n.schema.contains(QChar(0)) || n.database.contains(QChar(0)))fail("请重新选择带完整名称的物化视图");
    if(p.readOnly || p.http.enabled)fail("刷新数据需要可写的直连或 SSH 连接");
    if (isSystemCatalogNode(p.driver, n)) fail("此菜单只操作用户对象");
    const auto name=viewQualifiedName(p,n);
    if(p.driver==K::Oracle){auto value=name;value.replace("'","''");return "DECLARE targets DBMS_UTILITY.UNCL_ARRAY; BEGIN targets(1) := '"+value+"'; DBMS_MVIEW.REFRESH(tab => targets); END;";}
    const bool incremental = p.driver == K::OpenGauss && n.tableProperties["incremental"].toBool();
    return QString(incremental ? "REFRESH INCREMENTAL MATERIALIZED VIEW " : "REFRESH MATERIALIZED VIEW ") + name;
}
}
