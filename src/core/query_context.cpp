#include "quesail/intersystems.hpp"
#include "dremio.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/query_context.hpp"
#include "quesail/catalog.hpp"
#include "quesail/spark_catalog.hpp"
namespace quesail {
void applyQuerySchema(Database& db,const ConnectionProfile& profile,const QString& schema,const Cancellation& token){
    if(schema.isEmpty())return;
    if (isGenericJdbc(profile.driver)) {
        if (schema.size()>512 || schema.contains(QChar::Null))
            throw std::runtime_error("Schema 名称无效。");
        auto current=db.jdbcMetadata(JdbcMetadata::CurrentSchema,{}, {},{1,4096,1024},token);
        if (current.cancelled || token->load()) throw std::runtime_error("Schema 切换已停止。");
        if (!current.error.isEmpty()) throw std::runtime_error(current.error.toStdString());
        if (current.rows.value(0).value(0).toString()!=schema)
            db.setQuerySchema(schema,token);
        current=db.jdbcMetadata(JdbcMetadata::CurrentSchema,{}, {},{1,4096,1024},token);
        if (current.cancelled || token->load()) throw std::runtime_error("Schema 切换已停止。");
        if (current.truncated || current.cellTruncated || !current.error.isEmpty() ||
            current.rows.value(0).value(0).toString()!=schema)
            throw std::runtime_error("JDBC 未确认所选 Schema。请在查询中使用完整限定名。");
        return;
    }
    if (profile.driver==DatabaseKind::BigQuery) {
        db.setQuerySchema(schema,token);
        return;
    }
    if (isSpanner(profile.driver))
        throw std::runtime_error("请在 SQL 中使用 Schema 限定名称");
    if(schema.size()>512 || schema.contains(QChar(0)))throw std::runtime_error("Schema 名称无效");
    if(profile.http.enabled)throw std::runtime_error("HTTP 隧道不保留会话，不能切换默认 Schema；请使用 Schema 限定名称");
    QString sql;
    if (profile.driver==DatabaseKind::Cache) {
        // Caché only exposes instance and namespace default-schema settings.
        // SQL generated for this driver qualifies its object names explicitly.
        return;
    }
    if (profile.driver==DatabaseKind::Iris) {
        auto name=schema;
        name.replace("'","''");
        sql="SET OPTION DEFAULT_SCHEMA = '"+name+"'";
    } else if (isStreamingSql(profile.driver)) {
        const auto command=profile.driver==DatabaseKind::RisingWave ?
            "SELECT 1 FROM rw_catalog.rw_schemas WHERE name=$1" :
            "SELECT 1 FROM mz_catalog.mz_schemas s LEFT JOIN mz_catalog.mz_databases d ON s.database_id=d.id"
            " WHERE (d.name=current_database() OR s.database_id IS NULL) AND s.name=$1";
        const auto found=db.executeBound(command,{schema},{2,8192,1024},token);
        if (found.cancelled || token->load()) throw std::runtime_error("Schema 切换已停止");
        if (!found.error.isEmpty()) throw std::runtime_error(found.error.toStdString());
        if (found.rows.size()!=1) throw std::runtime_error("Schema 不存在或不可见");
        sql="SET search_path TO "+quoteIdentifier(schema,profile.driver);
    } else if(usesNativePostgres(profile.driver)){
        auto checked=db.executeBound("SELECT 1 FROM pg_namespace WHERE nspname=$1 AND has_schema_privilege(oid,'USAGE')",{schema},{},token);
        if(!checked.error.isEmpty())throw std::runtime_error(checked.error.toStdString());
        if(checked.cancelled || token->load())throw std::runtime_error("Schema 切换已停止");
        if(checked.rows.isEmpty())throw std::runtime_error("Schema 不存在或没有 USAGE 权限");
        // HighGo Oracle mode can change the case of an ordinary quoted name.
        const auto identifierKind = profile.driver == DatabaseKind::HighGo ? DatabaseKind::IvorySql : profile.driver;
        sql="SET search_path TO "+quoteIdentifier(schema,identifierKind);
    }else if(profile.driver==DatabaseKind::DuckDb) {
        const auto database = db.execute("SELECT current_database()", {}, token);
        if(!database.error.isEmpty())throw std::runtime_error(database.error.toStdString());
        if(database.cancelled || token->load())throw std::runtime_error("Schema 切换已停止");
        const auto catalog = database.rows.value(0).value(0).toString();
        if(catalog.isEmpty())throw std::runtime_error("无法读取 DuckDB Catalog");
        sql="USE "+quoteIdentifier(catalog,profile.driver)+'.'+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Ignite2 || profile.driver==DatabaseKind::Ignite3 || isCqlFamily(profile.driver)) {
        if (profile.driver==DatabaseKind::Ignite2) {
            const auto exists=db.executeBound("SELECT SCHEMA_NAME FROM SYS.SCHEMAS WHERE SCHEMA_NAME=?",
                {schema},{1,8192,512},token);
            if (exists.cancelled || token->load()) throw std::runtime_error("Ignite 2 Schema 切换已停止。");
            if (!exists.error.isEmpty()) throw std::runtime_error(exists.error.toStdString());
            if (exists.rows.isEmpty()) throw std::runtime_error("Ignite 2 Schema 不存在。");
        }
        db.setQuerySchema(schema,token);
        return;
    }else if(profile.driver==DatabaseKind::Dremio) {
        CatalogNode scope;
        scope.schema=schema;
        sql="USE "+dremioObjectName(scope);
    }else if(isTrinoFamily(profile.driver)) {
        if(profile.database.isEmpty())throw std::runtime_error("请先选择 Catalog，再切换 Schema");
        sql="USE "+quoteIdentifier(profile.database,profile.driver)+'.'+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Snowflake || profile.driver==DatabaseKind::DatabricksSql) {
        if (profile.database.isEmpty()) throw std::runtime_error("请先选择数据库或 Catalog。");
        sql="USE SCHEMA "+quoteIdentifier(profile.database,profile.driver)+'.'+quoteIdentifier(schema,profile.driver);
    }else if(usesSparkObjectDialect(profile.driver)) {
        if (!kyuubiSparkSession(db,profile,token))
            throw std::runtime_error("当前 Kyuubi 后端不支持 Spark Schema 切换。");
        CatalogNode context;
        context.kind="schema";
        context.schema=schema;
        sql="USE "+sparkNamespaceSql(profile,context);
    }else if(isHiveThrift(profile.driver) || usesTranswarpWarehouse(profile.driver) || profile.driver==DatabaseKind::Impala || profile.driver==DatabaseKind::Phoenix) {
        sql="USE "+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Exasol) {
        sql="OPEN SCHEMA "+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Vertica) {
        sql="SET SEARCH_PATH TO "+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Oscar) {
        sql="SET search_path TO "+quoteIdentifier(schema,profile.driver);
        // OSCAR maintenance DDL resolves DBMS_JOB through the current search path.
        if (schema!="PUBLIC") sql+=", \"PUBLIC\"";
    }else if(usesPostgresCompatibleSql(profile.driver) || profile.driver==DatabaseKind::Redshift)sql="SET search_path TO "+quoteIdentifier(schema,profile.driver);
    else if(usesJdbcCatalog(profile.driver) || profile.driver==DatabaseKind::Dameng || profile.driver==DatabaseKind::SunDb || profile.driver==DatabaseKind::XuguDb)sql="SET SCHEMA "+quoteIdentifier(schema,profile.driver);
    else if(usesOracleSql(profile.driver) || profile.driver==DatabaseKind::YashanDb)sql="ALTER SESSION SET CURRENT_SCHEMA = "+quoteIdentifier(schema,profile.driver);
    else throw std::runtime_error("此数据库不支持独立的会话 Schema 切换");
    auto result=db.execute(sql,{},token);
    if(!result.error.isEmpty())throw std::runtime_error(result.error.toStdString());
    if(result.cancelled || token->load())throw std::runtime_error("Schema 切换已停止");
}
}
