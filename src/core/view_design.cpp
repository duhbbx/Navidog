#include "quesail/intersystems.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/oscar.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/questdb.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/view_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include <QUuid>
#include <QVersionNumber>
#include <QSet>
#include <stdexcept>

namespace quesail {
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
    case K::CustomPostgres:case K::Doltgres:
    case K::HighGo:case K::Vastbase:case K::MogDb:return K::PostgreSQL;
    case K::SelectDb:return K::Doris;
    case K::GBase8a:return K::MySQL;
    default:return k;
    }
}
bool supportsViewDesign(DatabaseKind driver) {
    const auto k=viewSqlKind(driver);
    if (isInterSystems(k)) return true;
    return k==K::Dremio || k==K::Ignite2 || usesInformixObjectCatalog(k) || k==K::Oscar || k==K::SunDb || k==K::XuguDb || k==K::Redshift || k==K::QuestDb || k==K::Tdengine || hasAnalyticalJdbcWorkbench(k) || k==K::SQLite || isMySqlFamily(k) || usesPostgresCompatibleSql(k) || usesOracleSql(k) ||
        k==K::SQLServer || isH2Family(k) || k==K::HsqlDb || k==K::Derby || k==K::DuckDb || k==K::Db2 || usesSchemaOnlyJdbc(k) || k==K::Firebird ||
        k==K::BigQuery || isSpanner(k) || k==K::SapHana || k==K::ClickHouse || k==K::Doris || k==K::StarRocks || isTrinoFamily(k) || k==K::Databend || k==K::Snowflake || k==K::DatabricksSql || k==K::Hive || usesTranswarpWarehouse(k) || usesSparkObjectDialect(k) || k==K::Impala;
}
QString viewQualifiedName(const ConnectionProfile& p,const CatalogNode& n) {
    if (isInterSystems(p.driver)) return interSystemsRelationName(n,p.driver);
    if (p.driver==K::Dremio) return dremioObjectName(n);
    if (p.driver==K::KwDb) return kwdbQualifiedName(n);
    if (p.driver==K::QuestDb) return questDbName(n);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcName(p,n);
    if (p.driver==K::BigQuery) return bigQueryRelationName(p,n);
    if (isSpanner(p.driver)) return spannerObjectName(p,n);
    if (usesTranswarpWarehouse(p.driver)) return transwarpQualifiedName(p,n);
    if (usesSparkObjectDialect(p.driver)) return sparkQualifiedName(p,n);
    if (p.driver==K::Impala) return impalaQualifiedName(p,n);
    if (p.driver==K::Snowflake) return snowflakeQualifiedName(p,n);
    if (p.driver==K::DatabricksSql) return databricksQualifiedName(p,n);
    const auto k=viewSqlKind(p.driver);QStringList parts;
    if(isMySqlFamily(k) || isAnalyticalMySql(k) || k==K::ClickHouse || k==K::Databend)
        parts<< (n.database.isEmpty()?p.database:n.database);
    else if (k != K::Firebird) {
        if(isTrinoFamily(k))parts<<(n.database.isEmpty()?p.database:n.database);
        else if(k==K::DuckDb && !n.database.isEmpty() && n.database!=p.database)parts<<n.database;
        parts<<n.schema;
    }
    parts<<n.object;QStringList quoted;
    const auto quoteKind = p.driver == K::HighGo ? K::IvorySql :
        k == K::GoldenDb && n.kind == "materializedView" ? K::Oracle : k;
    for(const auto& part:parts)if(!part.isEmpty())quoted<<quoteIdentifier(part,quoteKind);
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
bool mysqlHeatWaveAvailable(Database& db, const Cancellation& cancel) {
    if (QVersionNumber::fromString(db.serverVersion()) < QVersionNumber(9,5) || cancel->load()) return false;
    try {
        const auto result = db.execute("SHOW GLOBAL STATUS LIKE 'rapid_plugin_bootstrapped'", {1,8192,1024}, cancel);
        return result.error.isEmpty() && !result.cancelled && !result.truncated && !result.cellTruncated &&
            result.rows.size() == 1 &&
            result.rows.front().value(0).toString().compare("rapid_plugin_bootstrapped",Qt::CaseInsensitive) == 0 &&
            result.rows.front().value(1).toString().compare("YES",Qt::CaseInsensitive) == 0;
    } catch (const std::exception&) {
        return false;
    }
}

bool oceanBaseMySqlMaterializedViewsAvailable(Database& db, const Cancellation& cancel) {
    const auto version = compilerDistributedMySqlVersion(K::OceanBase,DatabaseVersion::Auto,
                                                        DatabaseVersion::Unknown,db.serverVersion());
    if (!version || !version->couldMeet(4,3) || cancel->load()) return false;
    try {
        const auto result = db.execute("SELECT MVIEW_NAME FROM oceanbase.DBA_MVIEWS WHERE 1=0",
                                       {1,8192,1024},cancel);
        return result.error.isEmpty() && !result.cancelled;
    } catch (const std::exception&) {
        return false;
    }
}

bool polarDbMySqlMaterializedViewsAvailable(Database& db, const Cancellation& cancel) {
    if (cancel->load() || QVersionNumber::fromString(db.serverVersion()) < QVersionNumber(8,0))
        return false;
    try {
        const auto details = db.execute("SHOW VARIABLES LIKE 'polardb_version'",{2,8192,1024},cancel);
        if (details.cancelled || !details.error.isEmpty() || details.truncated || details.cellTruncated ||
            details.rows.size()!=1 || details.rows.front().value(0).toString().toLower()!="polardb_version")
            return false;
        const auto version = QVersionNumber::fromString(details.rows.front().value(1).toString());
        const auto family = QVersionNumber(version.majorVersion(),version.minorVersion(),version.microVersion());
        return (family == QVersionNumber(8,0,1) && version >= QVersionNumber({8,0,1,1,51})) ||
            (family == QVersionNumber(8,0,2) && version >= QVersionNumber({8,0,2,2,31}));
    } catch (const std::exception&) {
        return false;
    }
}

QueryResult readPolarDbXRelations(Database& db, const QString& database, const Cancellation& cancel) {
    if (database.isEmpty()) fail("请选择 PolarDB-X 数据库。");
    auto result = db.execute("SHOW FULL TABLES FROM " + quoteIdentifier(database,K::PolarDbX),
                             {10000,8*1024*1024,4096},cancel);
    if (!result.error.isEmpty() || result.cancelled || cancel->load()) return result;
    QSet<QString> tables, views;
    for (const auto& row : result.rows) {
        const auto type = row.value(1).toString();
        const auto name = row.value(0).toString().toCaseFolded();
        if (type == "BASE TABLE") tables << name;
        if (type == "VIEW") views << name;
    }
    const QString suffix = "_materialized";
    QVector<QVector<QVariant>> relations;
    for (const auto& row : result.rows) {
        const auto name = row.value(0).toString();
        const auto exact = name.toCaseFolded();
        const auto type = row.value(1).toString();
        if (type == "BASE TABLE") {
            // PolarDB-X stores materialized rows in the base table and the
            // stored SELECT in a companion view with the engine's suffix.
            const auto kind = views.contains(exact+suffix) ? "materializedView" : "table";
            relations << QVector<QVariant>{name,kind};
        } else if (type == "MATERIALIZED VIEW") {
            relations << QVector<QVariant>{name,"materializedView"};
        } else if (type == "VIEW" && !(exact.endsWith(suffix) && tables.contains(exact.chopped(suffix.size())))) {
            relations << QVector<QVariant>{name,"view"};
        }
    }
    result.rows = std::move(relations);
    result.columns = QStringList{"name","kind"};
    return result;
}

QString readPolarDbXMaterializedViewDefinition(Database& db, const ConnectionProfile& profile,
                                               const CatalogNode& node, const Cancellation& cancel) {
    const auto database = node.database.isEmpty() ? profile.database : node.database;
    const auto catalog = readPolarDbXRelations(db,database,cancel);
    if (catalog.cancelled || cancel->load()) fail("已停止");
    if (!catalog.error.isEmpty()) fail(catalog.error);
    if (catalog.truncated || catalog.cellTruncated || std::none_of(catalog.rows.cbegin(),catalog.rows.cend(),
        [&](const auto& row) { return row.value(0).toString()==node.object && row.value(1).toString()=="materializedView"; }))
        fail("无法确认 PolarDB-X 物化视图及其存储对象，请刷新目录。");
    auto companion = node;
    companion.object += "_Materialized";
    const auto found = db.executeDefinition("SHOW CREATE VIEW " + viewQualifiedName(profile,companion),
                                            {2,4*1024*1024,2*1024*1024},cancel);
    if (found.cancelled || cancel->load()) fail("已停止");
    if (!found.error.isEmpty()) fail(found.error);
    if (found.truncated || found.cellTruncated || found.rows.size()!=1)
        fail("无法完整读取 PolarDB-X 保存的查询定义。");
    const auto ddl = found.rows.front().value(1).toString().toUtf8();
    const auto parsed = sql::lex(std::string_view(ddl.constData(),ddl.size()),sql::Dialect::MySQL);
    if (parsed.diagnostics.empty()) {
        for (const auto& token : parsed.tokens) {
            if (token.kind!=sql::TokenKind::Word ||
                ddl.mid(token.begin,token.end-token.begin).toUpper()!="AS") continue;
            const auto query = QString::fromUtf8(ddl.mid(token.end)).trimmed();
            if (!query.isEmpty())
                return "CREATE MATERIALIZED VIEW " + viewQualifiedName(profile,node) + " AS " + query;
            break;
        }
    }
    fail("服务器未返回可识别的物化视图查询。");
}

bool isMySqlMaterializedViewDefinition(const QString& definition) {
    const auto bytes = definition.toUtf8();
    const auto parsed = sql::lex(bytes.toStdString(),sql::Dialect::MySQL);
    if (!parsed.diagnostics.empty()) return false;
    QByteArray previous;
    bool materialized = false;
    for (const auto& token : parsed.tokens) {
        if (token.kind == sql::TokenKind::Comment) continue;
        const auto word = bytes.mid(token.begin,token.end-token.begin).toUpper();
        if (previous.isEmpty() && word != "CREATE" && word != "ALTER") return false;
        if (token.kind == sql::TokenKind::Word && word == "VIEW") return materialized;
        if (token.kind == sql::TokenKind::Word && word == "MATERIALIZED" && previous != "=" && previous != "@")
            materialized = true;
        previous = word;
    }
    return false;
}

std::optional<bool> mysqlViewMaterialization(Database& db, const ConnectionProfile& profile,
                                               const CatalogNode& node, const Cancellation& cancel) {
    try {
        const auto result = db.execute("SHOW CREATE VIEW " + viewQualifiedName(profile,node),
                                      {1,2 * 1024 * 1024,1024 * 1024},cancel);
        const auto ddl = result.rows.value(0).value(1).toString();
        if (result.cancelled || !result.error.isEmpty() || result.cellTruncated || result.truncated || ddl.isEmpty())
            return std::nullopt;
        return isMySqlMaterializedViewDefinition(ddl);
    } catch (const std::exception&) {
        // Some users can browse and query views without access to their DDL.
        return std::nullopt;
    }
}

bool greatSqlMaterializedViewsAvailable(Database& db, const Cancellation& cancel) {
    try {
        const auto result = db.execute("SELECT VIEW_SCHEMA,VIEW_NAME FROM information_schema.MATERIALIZED_VIEWS LIMIT 0",
                                       {1,4096,1024},cancel);
        return !result.cancelled && !cancel->load() && result.error.isEmpty() && result.columns.size()==2;
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        return false;
    }
}

bool supportsMaterializedViewRefresh(DatabaseKind k) {
    if (k==K::KwDb || k==K::GBase8s || k==K::GBase8a || k==K::Oscar || k==K::Redshift || k==K::H2) return true;
    if (k==K::QuestDb) return true;
    if (hasOlapWorkbench(k) || k==K::BigQuery || k==K::Databend || k==K::DatabricksSql || k==K::Hive || usesTranswarpWarehouse(k)) return true;
    return (usesNativePostgres(k) && k!=K::Doltgres) || usesOracleSql(k) ||
        isTrinoFamily(k) || k==K::OpenGauss || k==K::GaussDb || usesRenamedPostgresCatalog(k) || usesSchemaOnlyJdbc(k) || k==K::ClickHouse || usesStandardMySqlDialect(k) || k==K::OceanBase ||
        k==K::PolarDbMySql || k==K::PolarDbX || k==K::GoldenDb;
}
bool hasClickHouseMaterializedViewIdentity(const CatalogNode& n) {
    return n.kind == "materializedView" && !QUuid(n.key).isNull();
}
QString readClickHouseViewIdentity(Database& db, const ConnectionProfile& p,
                                              const CatalogNode& node, const Cancellation& cancel) {
    const auto database = node.database.isEmpty() ? p.database : node.database;
    if (database.isEmpty() || node.object.isEmpty() || (node.kind != "view" && node.kind != "materializedView"))
        fail("请选择带完整名称的 ClickHouse 视图。");
    const QString engine = node.kind == "view" ? "View" : "MaterializedView";
    const auto result = db.executeBound(
        "SELECT toString(uuid) FROM system.tables WHERE database={ndg_b1:String} "
        "AND name={ndg_b2:String} AND engine={ndg_b3:String}",
        {database, node.object, engine}, {2, 4096, 1024}, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1)
        fail("未能确认对应的 ClickHouse 视图。");
    const auto identity = result.rows.front().value(0).toString();
    if (!QUuid(node.key).isNull() && QUuid(identity) != QUuid(node.key))
        fail("视图已变化，请刷新目录后重新选择。");
    return QUuid(identity).isNull() ? QString{} : identity;
}

QString clickHouseMaterializedViewAlterSql(const ConnectionProfile& p, const CatalogNode& node,
                                          const QString& definition, const QString& baseline) {
    struct Parts { QString header, query, comment; };
    const auto split = [](const QString& text) -> Parts {
        const auto bytes = text.toUtf8();
        const auto lexed = sql::lex(bytes.toStdString(), sql::Dialect::MySQL);
        if (!lexed.diagnostics.empty()) fail("物化视图定义包含词法错误");
        QVector<sql::Token> tokens;
        for (auto token : lexed.tokens)
            if (token.kind != sql::TokenKind::Comment) tokens << token;
        if (tokens.isEmpty()) fail("请输入物化视图定义");
        const auto value = [&](const sql::Token& token) {
            return bytes.mid(token.begin, token.end - token.begin);
        };
        if (value(tokens.last()) == ";") tokens.removeLast();
        int depth = 0, as = -1, comment = -1;
        for (int i = 0; i < tokens.size(); ++i) {
            const auto word = value(tokens[i]).toUpper();
            if (word == "(") ++depth;
            else if (word == ")") --depth;
            else if (depth == 0 && word == "AS" && as < 0) as = i;
            else if (depth == 0 && word == "COMMENT" && i + 2 == tokens.size() &&
                     tokens[i + 1].kind == sql::TokenKind::String) comment = i;
        }
        if (as < 0) fail("未找到物化视图的 AS 查询");
        int first = as + 1;
        int last = (comment < 0 ? int(tokens.size()) : comment) - 1;
        if (first < last && value(tokens[first]) == "(" && value(tokens[last]) == ")") {
            ++first;
            --last;
        }
        if (first > last || !QList<QByteArray>{"SELECT", "WITH"}.contains(value(tokens[first]).toUpper()))
            fail("物化视图定义需要 AS SELECT 或 AS WITH 查询");
        return {QString::fromUtf8(bytes.left(tokens[as].begin)).trimmed(),
                QString::fromUtf8(bytes.mid(tokens[first].begin, tokens[last].end - tokens[first].begin)).trimmed(),
                comment < 0 ? QString{} : QString::fromUtf8(
                    bytes.mid(tokens[comment].begin, tokens.last().end - tokens[comment].begin))};
    };
    const auto oldParts = split(baseline), newParts = split(definition);
    if (oldParts.header != newParts.header || oldParts.comment != newParts.comment)
        fail("编辑物化视图时只能修改 SELECT 查询。");
    return "ALTER TABLE " + viewQualifiedName(p, node) + " MODIFY QUERY " + newParts.query;
}
QString materializedViewRefreshSql(const ConnectionProfile& p,const CatalogNode& n) {
    if(n.kind!="materializedView" || !supportsMaterializedViewRefresh(p.driver))fail("此对象不支持刷新物化视图数据");
    if (p.driver==K::Oscar) return oscarMaterializedViewRefreshSql(p,n);
    if (p.driver==K::GBase8a) return gbaseMaterializedViewCommand(p,n,true);
    if (p.driver==K::H2) {
        if (p.readOnly || p.http.enabled || n.schema.isEmpty() || n.object.isEmpty() ||
            isSystemCatalogNode(p.driver,n)) fail("请选择 H2 用户物化视图。");
        return "REFRESH MATERIALIZED VIEW "+viewQualifiedName(p,n);
    }
    if (isTrinoFamily(p.driver)) {
        if (p.readOnly || p.http.enabled || n.database.isEmpty() || n.schema.isEmpty() ||
            n.object.isEmpty() || n.schema.compare("system", Qt::CaseInsensitive)==0 || isSystemCatalogNode(p.driver,n))
            fail("请选择用户 Catalog 中的物化视图。");
        return "REFRESH MATERIALIZED VIEW "+viewQualifiedName(p,n);
    }
    if (p.driver==K::Redshift) {
        if (p.readOnly || p.http.enabled || n.schema.isEmpty() || n.kind!="materializedView" ||
            isSystemCatalogNode(p.driver,n) || n.tableProperties.value("redshiftSubtype").toString()=="ICEBERG MATERIALIZED VIEW")
            fail("请选择当前数据库中的 Redshift 原生物化视图。");
        return "REFRESH MATERIALIZED VIEW "+viewQualifiedName(p,n);
    }
    if (p.driver==K::GBase8s) {
        if (p.readOnly || p.http.enabled || n.schema.isEmpty() || n.object.isEmpty() || isSystemCatalogNode(p.driver,n))
            fail("请选择当前数据库的用户物化视图。");
        return "REFRESH MATERIALIZED VIEW "+viewQualifiedName(p,n);
    }
    if (p.driver==K::QuestDb) {
        if (p.readOnly || p.http.enabled) fail("此连接不能刷新 QuestDB 物化视图");
        return "REFRESH MATERIALIZED VIEW " + questDbName(n) + " INCREMENTAL";
    }
    if (p.driver==K::BigQuery) {
        if (p.readOnly) fail("只读连接不能刷新物化视图。");
        bigQueryRelationName(p,n);
        return "CALL BQ.REFRESH_MATERIALIZED_VIEW("+bigQueryString(p.database.section('.',0,0)+"."+n.schema+"."+n.object)+")";
    }
    if (p.driver==K::TimescaleDb && n.tableProperties.value("timescaleContinuous").toBool()) {
        if (p.readOnly || p.http.enabled || isSystemCatalogNode(p.driver,n))
            fail("请选择可操作的用户连续聚合。");
        auto target=viewQualifiedName(p,n);
        target.replace("\\","\\\\").replace("'","''");
        return "CALL refresh_continuous_aggregate(E'" + target + "'::regclass, NULL, NULL)";
    }
    if (hasOlapWorkbench(p.driver)) {
        if (p.readOnly || isSystemCatalogNode(p.driver,n) || n.database.isEmpty())
            fail("请选择可写数据库中的物化视图。");
        return "REFRESH MATERIALIZED VIEW "+olapName(p,n)+(p.driver==K::StarRocks ? "":" COMPLETE");
    }
    if (p.driver==K::Databend) {
        if (p.readOnly || isSystemCatalogNode(p.driver,n) || n.object.isEmpty() || n.database.isEmpty())
            fail("请选择可写 Databend 数据库中的物化视图。");
        return "REFRESH MATERIALIZED VIEW "+viewQualifiedName(p,n);
    }
    const bool clickhouse = p.driver == K::ClickHouse;
    const bool mysql = usesStandardMySqlDialect(p.driver);
    const bool oceanBase = p.driver == K::OceanBase;
    const bool polar = p.driver == K::PolarDbMySql || p.driver == K::PolarDbX;
    const bool golden = p.driver == K::GoldenDb;
    if(n.object.isEmpty() || ((clickhouse || mysql || oceanBase || polar || golden) ? n.database.isEmpty() && p.database.isEmpty() : n.schema.isEmpty()) ||
       n.object.contains(QChar(0)) || n.schema.contains(QChar(0)) || n.database.contains(QChar(0)))
        fail("请重新选择带完整名称的物化视图");
    if(p.readOnly || p.http.enabled)fail("刷新数据需要可写的直连或 SSH 连接");
    if (isSystemCatalogNode(p.driver, n)) fail("此菜单只操作用户对象");
    const auto name=viewQualifiedName(p,n);
    if (mysql) return "SELECT COUNT(*) FROM " + name;
    if (p.driver==K::ArgoDb && n.tableProperties.value("argoMaterializedV2").toBool()) return "ALTER VIEW "+name+" REBUILD";
    if (p.driver==K::Hive || usesTranswarpWarehouse(p.driver)) return "ALTER MATERIALIZED VIEW "+name+" REBUILD";
    if (polar || p.driver==K::DatabricksSql) return "REFRESH MATERIALIZED VIEW " + name;
    if (golden) {
        const auto owner = n.database.isEmpty() ? p.database : n.database;
        static const QRegularExpression simple("^[A-Za-z_][A-Za-z0-9_$#]*$");
        if (!simple.match(owner).hasMatch() || !simple.match(n.object).hasMatch())
            fail("通过原生 SQL 刷新含特殊字符的 GoldenDB 物化视图名。");
        return "CALL SYS.DBMS_MVIEW.REFRESH('" + owner + "." + n.object + "')";
    }
    if (oceanBase) {
        if (n.database.isEmpty() || n.object.contains('.') || n.object.contains(','))
            fail("请选择所在数据库明确且名称不包含点或逗号的物化视图。");
        return "CALL DBMS_MVIEW.REFRESH(CONVERT(X'" +
            QString::fromLatin1(n.object.toUtf8().toHex()) + "' USING utf8mb4))";
    }
    if (clickhouse) {
        if (!hasClickHouseMaterializedViewIdentity(n) || !n.tableProperties["scheduledRefresh"].toBool())
            fail("只有具有定时刷新策略的物化视图可手动刷新");
        return "SYSTEM REFRESH VIEW " + name;
    }
    if (p.driver == K::YashanDb) {
        auto value = name;
        value.replace("'", "''");
        return "BEGIN SYS.DBMS_MVIEW.REFRESH('" + value + "'); END;";
    }
    if (usesOracleSql(p.driver)) {
        auto value = name;
        value.replace("'", "''");
        if (p.driver == K::OceanBaseOracle)
            return "BEGIN SYS.DBMS_MVIEW.REFRESH(list => '" + value + "'); END;";
        return "DECLARE targets DBMS_UTILITY.UNCL_ARRAY; BEGIN targets(1) := '" + value +
            "'; DBMS_MVIEW.REFRESH(tab => targets); END;";
    }
    const bool incremental = usesGaussCatalog(p.driver) && n.tableProperties["incremental"].toBool();
    return QString(incremental ? "REFRESH INCREMENTAL MATERIALIZED VIEW " : "REFRESH MATERIALIZED VIEW ") + name;
}
}
