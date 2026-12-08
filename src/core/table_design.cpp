#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "derby_objects.hpp"
#include "ignite3_objects.hpp"
#include "ignite2_objects.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/table_design.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "quesail/view_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/query_context.hpp"
#include "jdbc_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/sql.hpp"
#include "table_design_internal.hpp"
#include "dolt_catalog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/tdsql_table.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/data_edit.hpp"
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QVersionNumber>
#include <QSet>
#include <algorithm>
#include <stdexcept>
namespace quesail {
using design::tableDdlIdentifier;
using design::tableDdlName;
namespace {
using K=DatabaseKind;
QString genericJdbcPostgresTableId(Database&,const CatalogNode&,const Cancellation&);
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
bool mysql(K k) { return quesail::isMySqlFamily(k); }
QString literal(QString s,K kind) {
    if (kind==K::Snowflake) return snowflakeLiteral(s);
    if (kind==K::DatabricksSql) return databricksLiteral(s);
    if (usesHiveFieldDdl(kind) || usesSparkObjectDialect(kind) || kind==K::Impala) return hiveSqlLiteral(s);
    if(mysql(kind)) return s.isEmpty() ? "''" : "CONVERT(0x"+QString::fromLatin1(s.toUtf8().toHex())+" USING utf8mb4)";
    if(usesPostgresCompatibleSql(kind)) s.replace("\\","\\\\");
    s.replace("'","''"); return (usesPostgresCompatibleSql(kind) ? "E'" : kind==K::SQLServer ? "N'" : "'")+s+"'";
}
void validate(const TableColumn& c,K k) {
    if(c.name.trimmed().isEmpty() || c.name.contains(QChar::Null))fail("字段名不能为空或包含空字符");
    const auto typeTokens=design::tokens(c.type,k);if(typeTokens.isEmpty())fail("请填写字段类型");int typeDepth=0;const auto first=typeTokens.first().text.toUpper();
    const QStringList forbidden{"DEFAULT","NOT","NULL","PRIMARY","UNIQUE","REFERENCES","CHECK","CONSTRAINT","COMMENT","COLLATE","AUTO_INCREMENT","GENERATED","IDENTITY","DROP","CREATE","ALTER","SELECT","INSERT","UPDATE","DELETE"};
    if (k==K::DatabricksSql || usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) {
        int angles=0;
        for (const auto& token:typeTokens) {
            if (token.kind==sql::TokenKind::Comment || token.kind==sql::TokenKind::String)
                fail("字段类型不能包含字符串或注释。");
            if (token.kind==sql::TokenKind::Word && forbidden.contains(token.text.toUpper()))
                fail("字段类型栏请仅填写数据类型。");
            if (token.kind!=sql::TokenKind::Symbol) continue;
            if (token.text=="<") ++angles;
            else if (token.text==">" || token.text==">>") angles-=token.text.size();
            else if (token.text=="(") ++typeDepth;
            else if (token.text==")") --typeDepth;
            else if ((token.text!="," || (!angles && !typeDepth)) && (token.text!=":" || !angles))
                fail("字段类型格式无效。");
            if (angles<0 || typeDepth<0) fail("字段类型括号不匹配。");
        }
        if (angles || typeDepth) fail("字段类型括号不匹配。");
    } else for(const auto& t:typeTokens){if(t.kind==sql::TokenKind::Comment)fail("类型不能包含注释");if(t.kind==sql::TokenKind::Word && forbidden.contains(t.text.toUpper()))fail("类型栏请仅填写类型，属性使用对应控件");if(t.kind==sql::TokenKind::String && first!="ENUM" && first!="SET")fail("类型字符串仅用于 ENUM / SET");if(t.kind==sql::TokenKind::Symbol){if(t.text=="(")++typeDepth;else if(t.text==")"){if(--typeDepth<0)fail("类型括号不匹配");}else if(t.text!="," && t.text!="[" && t.text!="]" && t.text!=".")fail("字段类型格式不支持："+c.type);else if(t.text=="," && typeDepth==0)fail("字段类型必须为单个类型");}}
    if(typeDepth)fail("类型括号不匹配");
    if(!c.generatedExpression.isEmpty()){design::expression(c.generatedExpression,k);if(!c.defaultExpression.isEmpty() || c.autoIncrement)fail("生成字段不能同时设置默认值或自增");}
    if(c.autoIncrement && !c.defaultExpression.isEmpty())fail("自增 / 标识字段不能同时设置默认值");
    if(k==K::DuckDb && c.autoIncrement) fail("DuckDB 自增字段请使用序列和 nextval() 默认值");
    if(k==K::Dameng && (!c.generatedExpression.isEmpty() || !c.collation.isEmpty()))
        fail("达梦生成表达式和字段排序规则请通过 SQL 修改");
    if(c.defaultExpression.trimmed().isEmpty())return;
    auto bytes=c.defaultExpression.toUtf8();auto lexed=sql::lex(std::string_view(bytes.constData(),bytes.size()),scriptDialect(k));int depth=0;
    if(!lexed.diagnostics.empty())fail("默认值表达式未闭合");
    for(auto t:lexed.tokens) {
        auto text=bytes.mid(t.begin,t.end-t.begin);
        if(t.kind==sql::TokenKind::Comment)fail("默认值不能包含注释");
        if(t.kind!=sql::TokenKind::Symbol)continue;
        if(text=="(")++depth;
        else if(text==")"){if(--depth<0)fail("默认值括号不匹配");}
        else if(text==";" || (text=="," && depth==0))fail("默认值必须是单个表达式");
    }
    if(depth)fail("默认值括号不匹配");
}
QString columnSql(const TableColumn& c,K k,bool attributes=true) {
    static const QRegularExpression invalidLength(R"(^\s*(?:CHAR|VARCHAR|NCHAR|NVARCHAR|VARCHAR2|NVARCHAR2|BINARY|VARBINARY)\s*\(\s*(?:[0-9]+|MAX)\s*,)",
                                                  QRegularExpression::CaseInsensitiveOption);
    if (invalidLength.match(c.type).hasMatch())
        fail(QString("字段 %1 的类型只接受一个长度参数，不能指定小数位。").arg(c.name));
    auto out=tableDdlIdentifier(c.name,k)+" "+c.type.trimmed();
    if((usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) && (c.autoIncrement || !c.generatedExpression.isEmpty() || !c.collation.isEmpty()))
        fail("此存储引擎的通用表设计不支持标识、生成列或列排序规则。");
    if(k==K::SQLite && c.autoIncrement){if(c.type.compare("INTEGER",Qt::CaseInsensitive)!=0 || !c.primaryKey)fail("SQLite 自增字段必须为 INTEGER 主键");out+=" PRIMARY KEY AUTOINCREMENT";}
    if(!c.collation.isEmpty())out+=" COLLATE "+tableDdlIdentifier(c.collation,k);
    if(!c.generatedExpression.isEmpty()) {
        design::expression(c.generatedExpression,k);
        if(k==K::SQLServer)out=tableDdlIdentifier(c.name,k)+" AS ("+c.generatedExpression+")"+(c.generation=="STORED"?" PERSISTED":"");
        else if(usesOracleSql(k) || k==K::YashanDb || k==K::DuckDb)out+=" GENERATED ALWAYS AS ("+c.generatedExpression+") VIRTUAL";
        else if (k==K::Snowflake) out+=" AS ("+c.generatedExpression+")";
        else if (k==K::DatabricksSql) out+=" GENERATED ALWAYS AS ("+c.generatedExpression+")";
        else if(isH2Family(k) || k==K::HsqlDb || k==K::Derby || k==K::Firebird || k==K::Db2)out+=" GENERATED ALWAYS AS ("+c.generatedExpression+")";
        else out+=" GENERATED ALWAYS AS ("+c.generatedExpression+") "+(c.generation=="VIRTUAL" && k!=K::PostgreSQL?"VIRTUAL":"STORED");
    }else {
        if(c.autoIncrement && k!=K::SQLite) {
            if(mysql(k)) out+=" AUTO_INCREMENT";
            else if(k==K::SQLServer) out+=" IDENTITY(1,1)";
            else if(k==K::Dameng) out+=" IDENTITY";
            else if(k==K::Snowflake) out+=" AUTOINCREMENT";
            else out+=" GENERATED "+QString(c.generation=="ALWAYS"?"ALWAYS":"BY DEFAULT")+" AS IDENTITY";
        }
        if(!c.defaultExpression.trimmed().isEmpty())out+=" DEFAULT "+c.defaultExpression.trimmed();
    }
    if(!c.nullable || c.primaryKey || ((k==K::Dameng || k==K::Firebird) && c.autoIncrement))
        out+=k==K::Hive ? " NOT NULL ENABLE" : " NOT NULL";
    else if(!usesHiveFieldDdl(k) && !usesSparkObjectDialect(k) && k!=K::Impala && k!=K::SQLite && k!=K::Firebird && k!=K::Db2 && k!=K::DatabricksSql && c.generatedExpression.isEmpty())out+=" NULL";
    if(attributes && !c.attributes.isEmpty())out+=" "+c.attributes;
    if(mysql(k) && !c.comment.isEmpty())out+=" COMMENT "+design::ddlLiteral(c.comment,k);
    if ((k==K::Snowflake || k==K::DatabricksSql || usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) && !c.comment.isEmpty()) out+=" COMMENT "+literal(c.comment,k);
    return out;
}
QString mariaDefault(QString text,bool noBackslash,QString& protectedReason){
    if(text.size()<2 || !text.startsWith('\'') || !text.endsWith('\'')){
        if(text.contains('\\'))protectedReason="默认表达式含复杂转义，请使用完整 SQL 修改该字段。";return text;
    }
    QString value;bool valid=true;
    for(int i=1;i<text.size()-1;++i){auto c=text[i];
        if(c=='\''){if(i+1<text.size()-1 && text[i+1]=='\''){value+='\'';++i;}else{valid=false;break;}}
        else if(c=='\\' && !noBackslash){if(i+1<text.size()-1 && (text[i+1]=='\'' || text[i+1]=='\\'))value+=text[++i];else{valid=false;break;}}
        else value+=c;
    }
    if(!valid || value.contains('\\')){protectedReason="默认值含复杂转义，请使用完整 SQL 修改该字段。";return text;}
    value.replace("'","''");return "'"+value+"'";
}
QStringList primary(const TableDefinition& d,bool original=false) {
    QVector<TableColumn> cols;for(auto c:d.columns)if(c.primaryKey)cols<<c;
    std::stable_sort(cols.begin(),cols.end(),[](auto a,auto b){return a.primaryKey<b.primaryKey;});
    QStringList out;for(auto c:cols)out<<(original ? c.originalName : c.name);return out;
}
bool sameProperties(const TableColumn& a,const TableColumn& b) {
    return std::tie(a.type,a.nullable,a.defaultExpression,a.primaryKey,a.comment,a.autoIncrement,a.generatedExpression,a.generation,a.collation,a.attributes)==std::tie(b.type,b.nullable,b.defaultExpression,b.primaryKey,b.comment,b.autoIncrement,b.generatedExpression,b.generation,b.collation,b.attributes);
}
QueryResult checked(Database& db,const QString& sql,const Cancellation& cancel,QueryLimits limits={}) {
    auto r=db.execute(sql,limits,cancel);if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("表结构超过读取上限，未加载不完整结构");return r;
}

int mySqlIntegerWidth(const QString& type) {
    const auto base = type.toLower().section(QRegularExpression("[(\\s]"), 0, 0);
    if (base == "tinyint") return 8;
    if (base == "smallint") return 16;
    if (base == "mediumint") return 24;
    if (base == "int" || base == "integer") return 32;
    if (base == "bigint") return 64;
    return 0;
}

void validateMySqlForeignKeys(Database& db, const ConnectionProfile& profile, const TableDefinition& before,
                              const TableDefinition& after, const Cancellation& cancel) {
    const auto localColumn = [&](const QString& name) -> const TableColumn* {
        for (const auto& field : after.columns)
            if (field.name.compare(name, Qt::CaseInsensitive) == 0) return &field;
        return nullptr;
    };
    for (const auto& key : after.objects) {
        if (key.kind != TableObjectKind::ForeignKey || before.objects.contains(key)) continue;
        const auto database = key.referenceSchema.isEmpty() ? after.node.database : key.referenceSchema;
        if (database.isEmpty() || key.referenceTable.isEmpty()) continue;
        const bool self = database == after.node.database && key.referenceTable == after.node.object;
        if (profile.driver == K::OceanBase && !self) {
            const auto container = oceanBaseMaterializedContainers(db, database, cancel, key.referenceTable)
                .value(key.referenceTable);
            if (!container.isEmpty())
                fail(QString("外键 %1 不能引用物化视图 %2 的内部容器表 %3.%4。请选择有主键或相应索引的普通表。")
                     .arg(key.name, container, database, key.referenceTable));
        }
        QHash<QString, QPair<QString, QString>> parentColumns;
        if (self) {
            for (const auto& field : after.columns)
                parentColumns.insert(field.name.toCaseFolded(), {field.type, field.collation});
        } else {
            QueryResult metadata;
            try {
                metadata = db.executeBound("SELECT COLUMN_NAME,COLUMN_TYPE,COLLATION_NAME "
                    "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",
                    {database, key.referenceTable}, {4096, 2 * 1024 * 1024, 8192}, cancel);
            } catch (const std::exception&) {
                continue; // The server still validates when catalog access is unavailable.
            }
            if (metadata.cancelled || cancel->load()) fail("保存已停止");
            if (!metadata.error.isEmpty() || metadata.truncated || metadata.cellTruncated || metadata.rows.isEmpty())
                continue;
            for (const auto& row : metadata.rows)
                parentColumns.insert(row.value(0).toString().toCaseFolded(),
                                     {row.value(1).toString(), row.value(2).toString()});
        }
        if (!self && !key.referenceColumns.isEmpty()) {
            QueryResult indexes;
            try {
                indexes = db.executeBound("SELECT INDEX_NAME,SEQ_IN_INDEX,COLUMN_NAME,SUB_PART "
                    "FROM information_schema.STATISTICS WHERE TABLE_SCHEMA=? AND TABLE_NAME=? "
                    "ORDER BY INDEX_NAME,SEQ_IN_INDEX", {database, key.referenceTable},
                    {4096, 2 * 1024 * 1024, 1024}, cancel);
            } catch (const std::exception&) {
                // When catalog access is denied, leave the decision to the server.
                indexes.error = "索引目录不可读取";
            }
            if (indexes.cancelled || cancel->load()) fail("保存已停止");
            if (indexes.error.isEmpty() && !indexes.truncated && !indexes.cellTruncated) {
                QHash<QString, int> matched;
                for (const auto& row : indexes.rows) {
                    const int position = row.value(1).toInt() - 1;
                    if (position >= 0 && position < key.referenceColumns.size() &&
                        matched.value(row.value(0).toString()) == position && row.value(3).isNull() &&
                        row.value(2).toString().compare(key.referenceColumns[position], Qt::CaseInsensitive) == 0)
                        ++matched[row.value(0).toString()];
                }
                if (!matched.values().contains(key.referenceColumns.size()))
                    fail(QString("外键 %1 引用 %2.%3 (%4)，父表没有按该顺序起始的完整字段索引。")
                         .arg(key.name, database, key.referenceTable, key.referenceColumns.join("、")));
            }
        }
        for (int i = 0; i < key.columns.size() && i < key.referenceColumns.size(); ++i) {
            const auto* from = localColumn(key.columns[i]);
            if (!from) continue;
            const auto target = key.referenceColumns[i];
            const auto to = parentColumns.constFind(target.toCaseFolded());
            if (to == parentColumns.cend())
                fail(QString("外键 %1 引用的字段不存在：%2.%3.%4").arg(key.name, database, key.referenceTable, target));
            const int localWidth = mySqlIntegerWidth(from->type);
            const int parentWidth = mySqlIntegerWidth(to->first);
            static const QRegularExpression character(R"(^(?:var)?char\b)", QRegularExpression::CaseInsensitiveOption);
            const bool incompatible = (localWidth && parentWidth && (localWidth != parentWidth ||
                from->type.contains("unsigned", Qt::CaseInsensitive) != to->first.contains("unsigned", Qt::CaseInsensitive))) ||
                (localWidth && character.match(to->first).hasMatch()) ||
                (parentWidth && character.match(from->type).hasMatch());
            if (incompatible)
                fail(QString("外键 %1 的字段类型不匹配：%2（%3）引用 %4.%5.%6（%7）。请统一两端类型和整数符号。")
                    .arg(key.name, from->name, from->type, database, key.referenceTable, target, to->first));
            const auto collation = from->collation.isEmpty() ? after.collation : from->collation;
            if (!collation.isEmpty() && !to->second.isEmpty() && collation.compare(to->second, Qt::CaseInsensitive) != 0)
                fail(QString("外键 %1 的字符排序规则不匹配：%2（%3）引用 %4.%5.%6（%7）。")
                    .arg(key.name, from->name, collation, database, key.referenceTable, target, to->second));
        }
    }
}

void executeTableDdl(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                     const QString& sql, const Cancellation& cancel) {
    const auto execute=[&] {
        const auto response=db.executeDefinition(sql,{},cancel);
        if (response.cancelled) fail("保存已停止");
        if (!response.error.isEmpty()) {
            auto error = response.error;
            if (profile.driver == K::OceanBase &&
                error.contains("Alter mv container table not supported", Qt::CaseInsensitive))
                error += "\n该表由物化视图管理，修改主键或字段请在普通基表上操作。";
            if (isMySqlFamily(profile.driver) && sql.contains("FOREIGN KEY", Qt::CaseInsensitive) &&
                error.contains("foreign key", Qt::CaseInsensitive))
                error += "\n请核对引用表和字段、两端类型与字符排序规则、父表索引及现有数据是否存在孤立引用。";
            fail(error);
        }
    };
    const auto table=tableQualifiedName(profile,node);
    const auto dropPrefix="DROP INDEX "+table+"@";
    const QString cascade=" CASCADE";
    if (profile.driver!=K::CockroachDb || !sql.startsWith(dropPrefix) || !sql.endsWith(cascade)) {
        execute();
        return;
    }
    const auto index=design::unquote(sql.mid(dropPrefix.size(),sql.size()-dropPrefix.size()-cascade.size()));
    checked(db,"BEGIN ISOLATION LEVEL SERIALIZABLE",cancel);
    try {
        // CockroachDB needs CASCADE to remove the index's own UNIQUE constraint.
        // Check for independent foreign keys within the same serializable transaction.
        checked(db,"SET LOCAL autocommit_before_ddl=off",cancel);
        const auto dependents=checked(db,"SELECT f.conname FROM pg_catalog.pg_constraint f "
            "JOIN pg_catalog.pg_index i ON i.indexrelid=f.conindid "
            "JOIN pg_catalog.pg_class c ON c.oid=i.indexrelid WHERE f.contype='f' AND i.indrelid="+
            literal(table,profile.driver)+"::regclass AND c.relname="+literal(index,profile.driver)+" LIMIT 1",cancel);
        if (!dependents.rows.isEmpty()) fail("此唯一约束被外键引用，请先处理依赖关系");
        execute();
        checked(db,"COMMIT",cancel);
    } catch (...) {
        try { checked(db,"ROLLBACK",cancellation()); } catch (...) {}
        throw;
    }
}
}
QString tableQualifiedName(const ConnectionProfile& p,const CatalogNode& n) {
    if (isInterSystems(p.driver)) return interSystemsRelationName(n,p.driver);
    if (p.driver==K::Materialize) return materializeQualifiedName(n);
    if (p.driver==K::Dremio) return dremioObjectName(n);
    if (p.driver==K::QuestDb) return questDbName(n);
    if (p.driver==K::Tdengine) return tdengineName(n);
    if (p.driver==K::IoTDb) return iotdbObjectName(p,n);
    if (p.driver==K::KwDb) return kwdbQualifiedName(n);
    if (p.driver==K::CnosDb) return cnosDbName(n);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcName(p,n);
    if (hasOlapWorkbench(p.driver)) return olapName(p,n);
    if (p.driver==K::Databend) return databendTableName(p,n);
    if (p.driver==K::ClickHouse) return clickHouseTableName(p,n);
    if (p.driver==K::BigQuery) return bigQueryRelationName(p,n);
    if (isSpanner(p.driver)) return spannerObjectName(p,n);
    if (p.driver==K::ManticoreSearch) return manticoreTableName(n);
    if (p.driver==K::Access) return accessTableName(n);
    if (p.driver==K::Kylin) return kylinQualifiedName(n);
    if (usesTranswarpWarehouse(p.driver)) return transwarpQualifiedName(p,n);
    if (p.driver==K::Snowflake) return snowflakeQualifiedName(p,n);
    if (p.driver==K::DatabricksSql) return databricksQualifiedName(p,n);
    if (usesSparkObjectDialect(p.driver)) return sparkQualifiedName(p,n);
    if (p.driver==K::Impala) return impalaQualifiedName(p,n);
    if(isTrinoFamily(p.driver) || n.kind=="view" || n.kind=="materializedView")return viewQualifiedName(p,n);
    QStringList parts;
    if(mysql(p.driver) && !n.database.isEmpty())parts<<n.database;
    else {
        if(p.driver==K::DuckDb && !n.database.isEmpty() && n.database!=p.database)parts<<n.database;
        if(p.driver!=K::Firebird && !n.schema.isEmpty())parts<<n.schema;
    }
    parts<<n.object;for(auto& part:parts)part=quoteIdentifier(part,p.driver);return parts.join('.');
}
QHash<QString, QString> oceanBaseMaterializedContainers(Database& db, const QString& database,
                                                        const Cancellation& cancel, const QString& table) {
    QHash<QString, QString> containers;
    if (database.isEmpty()) return containers;
    QString sql = "SELECT CONTAINER_NAME,MVIEW_NAME FROM oceanbase.DBA_MVIEWS WHERE BINARY OWNER=BINARY ?";
    QVector<QVariant> bindings{database};
    if (!table.isEmpty()) {
        sql += " AND BINARY CONTAINER_NAME=BINARY ?";
        bindings << table;
    }
    try {
        const auto result = db.executeBound(sql, bindings, {4096, 2*1024*1024, 1024}, cancel);
        if (result.error.isEmpty() && !result.cancelled && !result.truncated && !result.cellTruncated)
            for (const auto& row : result.rows)
                if (!row.value(0).toString().isEmpty() && !row.value(1).toString().isEmpty())
                    containers.insert(row.value(0).toString(), row.value(1).toString());
    } catch (const std::exception&) {
        // Optional catalog access on versions and tenants without materialized views.
    }
    return containers;
}

TableDefinition readTableDefinition(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel,bool details) {
    if (isGenericJdbc(p.driver)) {
        auto table=readGenericJdbcTable(db,node,cancel,details);
        if (details && genericJdbcTableDesignDialect(table.node)==K::PostgreSQL)
            table.node.key=genericJdbcPostgresTableId(db,table.node,cancel);
        if (details && genericJdbcTableDesignDialect(table.node)==K::PostgreSQL && table.node.key.isEmpty())
            table.node.tableProperties.remove("jdbcTableDesignProduct");
        return table;
    }
    if (isInterSystems(p.driver)) return readInterSystemsTable(db,p,node,cancel,details);
    if (p.driver==K::Materialize) return readMaterializeTable(db,p,node,cancel,details);
    if (p.driver==K::RisingWave) return readRisingWaveTable(db,p,node,cancel,details);
    if (p.driver==K::Dremio) return readDremioTable(db,node,cancel,details);
    if (p.driver==K::GBase8a && node.kind=="materializedView") {
        const auto materialized=readGbaseMaterializedView(db,p,node,cancel);
        auto relation=materialized.node;
        relation.kind="view";
        auto fields=readAnalyticalJdbcTable(db,p,relation,cancel,details);
        fields.node=materialized.node;
        return fields;
    }
    if (p.driver==K::H2 && node.kind=="materializedView") return readH2MaterializedColumns(db,p,node,cancel);
    if (isTrinoFamily(p.driver)) {
        auto target = node;
        if (target.database.isEmpty()) target.database = p.database;
        if (target.database.isEmpty() || target.schema.isEmpty() || target.object.isEmpty())
            fail("请选择 Catalog 与 Schema 下的表或视图。");
        const auto name = tableQualifiedName(p,target);
        const auto fields = checked(db,"SHOW COLUMNS FROM "+name,cancel,{4096,4*1024*1024,16384});
        if (fields.rows.isEmpty() || fields.truncated || fields.cellTruncated)
            fail("未完整读取表字段。");
        TableDefinition definition;
        definition.exists = true;
        definition.node = target;
        for (const auto& row : fields.rows) {
            TableColumn field;
            field.name = field.originalName = row.value(0).toString();
            field.type = row.value(1).toString();
            field.comment = row.value(3).toString();
            if (field.name.isEmpty() || field.type.isEmpty()) fail("字段目录不完整。");
            definition.columns << field;
        }
        definition.detailsLoaded = details;
        if (details) {
            const auto catalog=quoteIdentifier(target.database,p.driver);
            const auto attributes=db.executeBound("SELECT column_name,is_nullable,column_default FROM "+catalog+
                ".information_schema.columns WHERE table_schema=? AND table_name=? ORDER BY ordinal_position",
                {target.schema,target.object},{4096,4*1024*1024,16384},cancel);
            if (attributes.cancelled || cancel->load()) fail("操作已停止。");
            if (!attributes.error.isEmpty()) fail(attributes.error);
            if (attributes.truncated || attributes.cellTruncated || attributes.rows.size()!=definition.columns.size())
                fail("未读到完整字段属性。");
            for (int i=0;i<definition.columns.size();++i) {
                auto& field=definition.columns[i];
                const auto& attribute=attributes.rows[i];
                const auto nullable=attribute.value(1).toString();
                if (attribute.value(0).toString()!=field.name || (nullable!="YES" && nullable!="NO"))
                    fail("字段目录发生变化，请刷新。");
                field.nullable=nullable=="YES";
                field.defaultExpression=attribute.value(2).toString();
            }
            const auto source = checked(db,definitionSql(p,target),cancel,{2,4*1024*1024,1048576});
            definition.rawSql = source.rows.value(0).value(0).toString();
            if (source.rows.size()!=1 || source.truncated || source.cellTruncated || definition.rawSql.isEmpty())
                fail("未完整读取原生对象定义。");
            if (p.driver==K::PrestoSql && target.kind=="table") {
                const auto tokens=design::tokens(definition.rawSql,p.driver);
                int depth=0, fieldIndex=-1;
                bool expectingName=false;
                for (int i=0;i<tokens.size();++i) {
                    const auto& token=tokens[i];
                    if (token.text=="(") { if (++depth==1) expectingName=true; continue; }
                    if (token.text==")") { if (--depth==0) break; continue; }
                    if (depth!=1) continue;
                    if (token.text==",") { expectingName=true; continue; }
                    if (expectingName) {
                        ++fieldIndex;
                        if (fieldIndex>=definition.columns.size() ||
                            design::unquote(token.text)!=definition.columns[fieldIndex].name)
                            fail("PrestoSQL 字段定义与目录不一致。");
                        expectingName=false;
                    } else if (token.kind==sql::TokenKind::Word && token.text.compare("NOT",Qt::CaseInsensitive)==0 &&
                        tokens.value(i+1).kind==sql::TokenKind::Word &&
                        tokens.value(i+1).text.compare("NULL",Qt::CaseInsensitive)==0)
                        definition.columns[fieldIndex].nullable=false;
                }
                if (fieldIndex+1!=definition.columns.size()) fail("PrestoSQL 原生字段定义不完整。");
            }
        }
        return definition;
    }
    if (p.driver==K::QuestDb) return readQuestDbTable(db,node,cancel,details);
    if (p.driver==K::Tdengine) return readTdengineTable(db,node,cancel,details);
    if (p.driver==K::IoTDb) return readIoTDbTable(db,p,node,cancel,details);
    if (p.driver==K::KwDb) return readKwDbTable(db,p,node,cancel,details);
    if (p.driver==K::CnosDb) return readCnosDbTable(db,p,node,cancel,details);
    if (p.driver==K::Ignite3) return readIgnite3Table(db,node,cancel,details);
    if (p.driver==K::Ignite2) return readIgnite2Table(db,node,cancel,details);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return readAnalyticalJdbcTable(db,p,node,cancel,details);
    if (hasOlapWorkbench(p.driver)) return readOlapTable(db,p,node,cancel,details);
    if (p.driver==K::Databend) return readDatabendTable(db,p,node,cancel,details);
    if (p.driver==K::ClickHouse) return readClickHouseTable(db,p,node,cancel,details);
    if (p.driver==K::SapHana) return readHanaTable(db,p,node,cancel,details);
    if (isSpanner(p.driver)) return readSpannerTable(db,p,node,cancel,details);
    if (p.driver==K::BigQuery) return readBigQueryTable(db,p,node,cancel,details);
    if (p.driver==K::ManticoreSearch) return readManticoreTable(db,node,cancel,details);
    if (p.driver==K::Access) return readAccessTable(db,node,cancel,details);
    if (isCqlFamily(p.driver)) return readCqlDataSchema(db,p,node,cancel);
    if (p.driver==K::Kylin) return readKylinTable(db,p,node,cancel);
    if (usesTranswarpWarehouse(p.driver)) return readTranswarpTable(db,p,node,cancel,details);
    if (p.driver==K::Snowflake) return readSnowflakeTable(db,p,node,cancel,details);
    if (p.driver==K::DatabricksSql) return readDatabricksTable(db,p,node,cancel,details);
    if (p.driver==K::Hive) return readHiveTable(db,p,node,cancel,details);
    if (usesSparkObjectDialect(p.driver)) return readSparkTable(db,p,node,cancel,details);
    if (p.driver==K::Impala) return readImpalaTable(db,p,node,cancel,details);
    if (usesOracleSql(p.driver) && node.schema.isEmpty()) {
        auto target = node;
        target.schema = checked(db, "SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", cancel)
            .rows.value(0).value(0).toString();
        if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        return readTableDefinition(db, p, target, cancel, details);
    }
    if ((isDistributedPostgres(p.driver) || p.driver==K::Doltgres) && node.schema.isEmpty()) {
        auto target=node;
        target.schema=checked(db,"SELECT current_schema()",cancel).rows.value(0).value(0).toString();
        if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        return readTableDefinition(db,p,target,cancel,details);
    }
    if (p.driver == K::Firebird) return design::readFirebirdTable(db, node, cancel, details);
    if (usesInformixObjectCatalog(p.driver)) return readInformixTable(db,node,cancel,p.driver);
    if (p.driver == K::DuckDb) return design::readDuckDbTable(db, node, cancel, details);
    if (usesSchemaOnlyJdbc(p.driver)) {
        auto target = node;
        target.database.clear();
        if (target.schema.isEmpty()) {
            const auto sql = p.driver == K::Dameng ? "SELECT SF_GET_SCHEMA_NAME_BY_ID(CURRENT_SCHID()) FROM SYS.SYSDUAL"
                : "SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual";
            const auto result = checked(db, sql, cancel);
            target.schema = result.rows.value(0).value(0).toString();
            if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        }
        auto table = readJdbcTable(db, target, cancel);
        if (p.driver == K::YashanDb && node.kind == "table") {
            const auto identities = db.executeBound("SELECT column_name,generation_type FROM SYS.ALL_TAB_IDENTITY_COLS "
                "WHERE owner=? AND table_name=? ORDER BY column_name", {target.schema,target.object},
                {512,1024*1024,8192}, cancel);
            if (identities.cancelled || cancel->load()) fail("操作已停止");
            if (!identities.error.isEmpty()) fail(identities.error);
            if (identities.truncated || identities.cellTruncated) fail("崖山标识列目录不完整");
            for (const auto& identity : identities.rows)
                for (auto& column : table.columns)
                    if (column.name == identity.value(0).toString()) {
                        column.autoIncrement = true;
                        column.generation = identity.value(1).toString();
                        column.protectedReason = "已有标识字段请通过 SQL 编辑";
                    }
        }
        table.detailsLoaded = false;
        if (details && node.kind != "view") readTableDetails(db, p, table, cancel);
        return table;
    }
    if (usesVerifiedJdbcBaseTables(p.driver)) {
        auto table=readJdbcTable(db,node,cancel,node.kind=="table",true);
        if (node.kind=="table") {
            table.node.key=verifiedJdbcTableIdentity(db,p.driver,node,cancel);
            table.node.tableProperties["verifiedJdbcWritable"]=!table.node.key.isEmpty();
        }
        return table;
    }
    if(usesJdbcCatalog(p.driver)){
        auto target = node;
        if ((usesPostgresTableDesignJdbc(p.driver) || p.driver == K::Db2 || isH2Family(p.driver) || p.driver==K::HsqlDb || p.driver==K::Derby ||
             hasGaussDatabaseNode(p.driver)) && target.schema.isEmpty()) {
            const auto sql = (p.driver == K::Db2 || p.driver==K::Derby) ? "VALUES CURRENT SCHEMA"
                : p.driver==K::HsqlDb ? "VALUES CURRENT_SCHEMA"
                : isH2Family(p.driver) ? "SELECT CURRENT_SCHEMA" : "SELECT current_schema()";
            target.schema = checked(db, sql, cancel).rows.value(0).value(0).toString();
            if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        }
        if (hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver))
            target.database=requirePostgresJdbcDatabase(db,target.database,cancel,p.driver);
        auto table = readJdbcTable(db,target,cancel,node.kind!="view",p.driver==K::HsqlDb || p.driver==K::Derby);
        if (p.driver==K::Derby && node.kind=="table" && !isSystemCatalogNode(p.driver,table.node)) {
            table.node.key=derbyTableId(db,table.node,cancel);
            if (table.node.key.isEmpty()) fail("无法确认 Derby 基表身份。");
        }
        if (hasJdbcTableObjects(p.driver) && node.kind!="view") table.detailsLoaded=false;
        if (details && hasJdbcTableObjects(p.driver) && node.kind!="view")
            readTableDetails(db,p,table,cancel);
        return table;
    }
    TableDefinition out;out.node=node;out.exists=true;const auto k=p.driver;
    auto lit=[&](QString x){return literal(x,k);};
    auto filter=" WHERE table_schema="+lit(node.schema)+" AND table_name="+lit(node.object);
    QueryResult r;
    if(k==K::SQLite || usesRemoteSqliteDialect(k)) {
        if (k==K::CloudflareD1) {
            r=checked(db,"PRAGMA main.table_xinfo("+quoteIdentifier(node.object,k)+")",cancel);
            if (r.truncated || r.cellTruncated) fail("D1 字段目录读取不完整。");
            for (auto& row : r.rows) {
                if (row.size()!=7) fail("D1 字段目录格式无效。");
                row.removeFirst();
            }
        } else {
            r=checked(db,"SELECT name,type,[notnull],dflt_value,pk,hidden FROM pragma_table_xinfo("+lit(node.object)+","+lit(node.schema.isEmpty()?"main":node.schema)+") ORDER BY cid",cancel);
        }
        for(auto row:r.rows) {TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();if(c.type.isEmpty())c.type="BLOB";c.nullable=!row[2].toBool();c.defaultExpression=row[3].toString();c.primaryKey=row[4].toInt();if(c.primaryKey)c.nullable=false;if(row[5].toInt())c.protectedReason="生成字段请使用 SQL 修改";out.columns<<c;}
    } else if(mysql(k)) {
        if (k==K::OceanBase && node.kind=="table" && details) {
            const auto view = oceanBaseMaterializedContainers(db, node.database, cancel, node.object).value(node.object);
            if (!view.isEmpty()) out.node.tableProperties["oceanbaseContainerView"] = view;
        }
        if(k==K::MariaDB){auto mode=checked(db,"SELECT @@SESSION.sql_mode",cancel);if(!mode.rows.isEmpty())out.sqlMode=mode.rows[0][0].toString();}
        filter=" WHERE table_schema="+lit(node.database)+" AND table_name="+lit(node.object);
        r=checked(db,"SELECT column_name,column_type,is_nullable,column_default,column_key,extra,collation_name,column_comment,generation_expression FROM information_schema.columns"+filter+" ORDER BY ordinal_position",cancel);
        int pk=0;
        for(auto row:r.rows) {
            TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();c.nullable=row[2].toString()=="YES";if(row[4].toString()=="PRI")c.primaryKey=++pk;
            auto extra=row[5].toString();
            if(row[3].isValid()) {
                auto d=row[3].toString();
                const bool temporal=QRegularExpression("^(CURRENT_TIMESTAMP|CURRENT_DATE|CURRENT_TIME)(\\([0-9]*\\))?$",QRegularExpression::CaseInsensitiveOption).match(d).hasMatch();
                const bool numericType=QRegularExpression("^(tinyint|smallint|mediumint|int|integer|bigint|decimal|numeric|float|double|real|bit|boolean|bool)\\b",QRegularExpression::CaseInsensitiveOption).match(c.type).hasMatch();
                if(k==K::MariaDB)c.defaultExpression=mariaDefault(d,out.sqlMode.split(',').contains("NO_BACKSLASH_ESCAPES"),c.protectedReason);
                else if(temporal)c.defaultExpression=d;
                else if(extra.contains("DEFAULT_GENERATED",Qt::CaseInsensitive))c.defaultExpression="("+design::mysqlMetadataExpression(d,c.protectedReason)+")";
                else if(numericType && QRegularExpression("^(?:-?(?:[0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)(?:[eE][+-]?[0-9]+)?|[bB]'[01]+')$").match(d).hasMatch())c.defaultExpression=d;
                else if(numericType){c.defaultExpression=d;c.protectedReason="复杂数值默认值请使用 SQL 修改";}
                else if(d.isEmpty())c.defaultExpression="''";
                else c.defaultExpression="0x"+QString::fromLatin1(d.toUtf8().toHex());
            }
            extra.remove(QRegularExpression("\\bDEFAULT_GENERATED\\b",QRegularExpression::CaseInsensitiveOption));
            c.collation=row[6].toString();
            c.attributes+=extra.trimmed();
            c.comment=row[7].toString();c.autoIncrement=extra.contains("auto_increment",Qt::CaseInsensitive);c.attributes.remove(QRegularExpression("\\bauto_increment\\b",QRegularExpression::CaseInsensitiveOption));
            if(extra.contains("GENERATED",Qt::CaseInsensitive)){if(row.size()>8 && !row[8].toString().isEmpty()){c.generatedExpression=row[8].toString();if(k==K::MySQL || k==K::PolarDbXStandard || k==K::GreatSql)c.generatedExpression=design::mysqlMetadataExpression(c.generatedExpression,c.protectedReason);else if(k==K::MariaDB && c.generatedExpression.contains('\\'))c.protectedReason="生成表达式含复杂转义，请使用完整 SQL 修改该字段。";c.generation=extra.contains("STORED",Qt::CaseInsensitive)?"STORED":"VIRTUAL";c.attributes.remove(QRegularExpression("\\b(?:VIRTUAL|STORED)\\s+GENERATED\\b",QRegularExpression::CaseInsensitiveOption));}else c.protectedReason="生成字段定义不可见";}
            out.columns<<c;
        }
    } else if(usesNativePostgres(k)) {
        const auto excludeHidden = k==K::CockroachDb && details ?
            QString(" AND NOT EXISTS(SELECT 1 FROM information_schema.columns c WHERE c.table_schema=s.nspname "
                    "AND c.table_name=t.relname AND c.column_name=a.attname AND c.is_hidden='YES')") : QString{};
        r=checked(db,"SELECT a.attname,format_type(a.atttypid,a.atttypmod),a.attnotnull::int,"
            "pg_get_expr(d.adbin,d.adrelid),"
            "COALESCE(array_position(i.indkey::smallint[],a.attnum)-array_lower(i.indkey::smallint[],1)+1,0)," +
            QString(k==K::HighGo || usesGaussWireCatalog(k) ? "COALESCE(pg_catalog.to_jsonb(a)->>'attidentity',''),"
                                            : "a.attidentity::text,")+
            QString(k==K::HighGo || k==K::PolarDbPostgres || k==K::YugabyteDb || k==K::OpenTenBase || usesGaussWireCatalog(k) ?
                "COALESCE(pg_catalog.to_jsonb(a)->>'attgenerated','') " : "a.attgenerated::text ")+
            "FROM pg_attribute a JOIN pg_class t ON t.oid=a.attrelid JOIN pg_namespace s ON s.oid=t.relnamespace "
            "LEFT JOIN pg_attrdef d ON d.adrelid=t.oid AND d.adnum=a.attnum "
            "LEFT JOIN pg_index i ON i.indrelid=t.oid AND i.indisprimary WHERE s.nspname="+lit(node.schema)+
            " AND t.relname="+lit(node.object)+" AND a.attnum>0 AND NOT a.attisdropped"+excludeHidden+
            " ORDER BY a.attnum",cancel);
        for(auto row:r.rows) {TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();c.nullable=!row[2].toBool();c.defaultExpression=row[3].toString();c.primaryKey=row[4].toInt();if(!row[5].toString().isEmpty()){c.autoIncrement=true;c.generation=row[5].toString()=="a"?"ALWAYS":"BY DEFAULT";if(!details)c.protectedReason="标识字段使用数据库默认值";}if(!row[6].toString().isEmpty()){c.generatedExpression=c.defaultExpression;c.defaultExpression.clear();c.generation="STORED";c.protectedReason="已有生成表达式请使用引擎支持的 SQL 修改";}out.columns<<c;}
    } else if(usesOracleSql(k)) {
        r=checked(db,"SELECT c.column_name,c.data_type,c.nullable,c.data_default,c.data_precision,c.data_scale,c.char_length,c.char_used,COALESCE(pk.position,0),c.virtual_column FROM all_tab_cols c LEFT JOIN (SELECT cc.owner,cc.table_name,cc.column_name,cc.position FROM all_cons_columns cc JOIN all_constraints ac ON ac.owner=cc.owner AND ac.constraint_name=cc.constraint_name WHERE ac.constraint_type='P') pk ON pk.owner=c.owner AND pk.table_name=c.table_name AND pk.column_name=c.column_name WHERE c.owner="+lit(node.schema)+" AND c.table_name="+lit(node.object)+" AND c.hidden_column='NO' ORDER BY c.column_id",cancel);
        for(auto row:r.rows) {TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();c.nullable=row[2].toString()=="Y";c.defaultExpression=row[3].toString().trimmed();c.primaryKey=row[8].toInt();if(c.type=="NUMBER" && row[4].isValid())c.type+="("+row[4].toString()+","+QString::number(row[5].toInt())+")";if(c.type=="VARCHAR2" || c.type=="CHAR" || c.type=="NVARCHAR2" || c.type=="NCHAR")c.type+="("+row[6].toString()+QString((c.type=="VARCHAR2" || c.type=="CHAR") ? (row[7].toString()=="C" ? " CHAR" : " BYTE") : "")+")";if(row[9].toString()=="YES" || c.defaultExpression.contains("NEXTVAL",Qt::CaseInsensitive))c.protectedReason="标识 / 生成字段请使用 SQL 修改";out.columns<<c;}
    } else if(k==K::SQLServer) {
        r=checked(db,"SELECT c.name,TYPE_NAME(c.user_type_id),c.is_nullable,d.definition,c.max_length,c.precision,c.scale,c.is_identity,c.is_computed,COALESCE(ic.key_ordinal,0),c.collation_name,c.system_type_id,COLUMNPROPERTY(c.object_id,c.name,'GeneratedAlwaysType') FROM sys.columns c LEFT JOIN sys.default_constraints d ON d.object_id=c.default_object_id LEFT JOIN sys.indexes i ON i.object_id=c.object_id AND i.is_primary_key=1 LEFT JOIN sys.index_columns ic ON ic.object_id=c.object_id AND ic.index_id=i.index_id AND ic.column_id=c.column_id WHERE c.object_id=OBJECT_ID("+lit(tableQualifiedName(p,node))+") ORDER BY c.column_id",cancel);
        for (const auto& row : r.rows) {
            TableColumn c;
            c.originalName = c.name = row[0].toString();
            c.type = row[1].toString();
            c.nullable = row[2].toBool();
            c.defaultExpression = row[3].toString();
            c.primaryKey = row[9].toInt();
            const auto t = c.type.toLower();
            if (QStringList{"varchar","nvarchar","char","nchar","binary","varbinary"}.contains(t)) {
                const int len = row[4].toInt();
                c.type += "(" + (len == -1 ? QString("MAX") : QString::number(len / (t.startsWith('n') ? 2 : 1))) + ")";
            } else if (t == "decimal" || t == "numeric") {
                c.type += "(" + row[5].toString() + "," + row[6].toString() + ")";
            }
            constexpr int rowVersionType = 189;
            c.autoIncrement = row[7].toBool();
            if (c.autoIncrement || row[8].toBool() || row[11].toInt() == rowVersionType || row[12].toInt() > 0)
                c.protectedReason = "标识、计算或系统生成字段";
            if (!row[10].toString().isEmpty())
                c.attributes = "COLLATE " + quoteIdentifier(row[10].toString(), k);
            out.columns << c;
        }
    } else fail("该数据库暂不支持表设计");
    if(out.columns.isEmpty())fail("未读取到表字段，请确认表存在且账号具有查看权限");
    if (k == K::TdSql && node.kind == "table" && !isSystemCatalogNode(k,node))
        readTdSqlTableRouting(db,p,out,cancel);
    if (k == K::GoldenDb && node.kind == "table" && !isSystemCatalogNode(k,node))
        readGoldenDbPlacement(db,p,out,cancel);
    if(details && node.kind!="view")readTableDetails(db,p,out,cancel);
    if (details && p.driver==K::TimescaleDb && node.kind=="table") {
        const auto hyper=readTimescaleHypertable(db,node,cancel);
        if (hyper.exists) {
            out.node.tableProperties["timescaleHypertable"]=true;
            out.node.tableProperties["timescaleAttachedSpaces"]=hyper.tablespaces;
            if (!hyper.dimensions.isEmpty()) {
                out.timescaleTimeColumn=hyper.dimensions.front().column;
                out.timescaleChunkInterval=hyper.dimensions.front().interval;
            }
        }
        out.node.tableProperties.remove("timescaleHypertableDraft");
    }
    return out;
}
QString createTableSql(const ConnectionProfile& p,const TableDefinition& after) {
    if (p.driver==K::KwDb && kwdbTimeSeries(after.node)) return kwdbTimeSeriesTableSql({},after).value(0);
    if (isInterSystems(p.driver)) return interSystemsTableChanges(p,{},after).value(0);
    if (p.driver==K::Materialize) return materializeTableChanges(p,{},after).value(0);
    if (p.driver==K::RisingWave) return risingWaveTableChanges(p,{},after).value(0);
    if (p.driver==K::QuestDb) return questDbTableChanges({},after).value(0);
    if (p.driver==K::Tdengine) return tdengineTableChanges({},after).value(0);
    if (p.driver==K::IoTDb && p.iotdbTable) return iotdbTableChanges({},after).value(0);
    if (p.driver==K::CnosDb) return cnosDbTableChanges({},after).value(0);
    if (p.driver==K::Ignite3) return ignite3CreateTable(after);
    if (p.driver==K::Ignite2) return ignite2CreateTable(after);
    if (p.driver==K::Dremio) return dremioTableChanges({},after).value(0);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcTableChanges(p,{},after).value(0);
    if (hasOlapWorkbench(p.driver)) return olapTableChanges(p,{},after).value(0);
    if (p.driver==K::Databend) return databendTableChanges(p,{},after).value(0);
    if (p.driver==K::ClickHouse) return clickHouseTableChanges(p,{},after).value(0);
    if (p.driver==K::BigQuery) return bigQueryTableChanges(p,{},after).value(0);
    if (isSpanner(p.driver)) return spannerTableChanges(p,{},after).value(0);
    if (p.driver==K::ManticoreSearch) return manticoreCreateTable(after);
    if (p.driver==K::Access) return accessTableDdl(after).value(0);
    if (p.driver == K::TdSql) validateTdSqlTableDesign({},after);
    if (p.driver == K::GoldenDb) validateGoldenDbTableDesign({},after);
    int autoCount=0,keyCount=0;for(const auto& c:after.columns){autoCount+=c.autoIncrement;keyCount+=c.primaryKey>0;}if(autoCount>1 && (mysql(p.driver) || p.driver==K::SQLite || p.driver==K::SQLServer || p.driver==K::Dameng))fail("此引擎一张表最多一个自增 / 标识字段");if(p.driver==K::SQLite && autoCount && after.withoutRowid)fail("WITHOUT ROWID 表不能使用 AUTOINCREMENT");if(p.driver==K::SQLite && autoCount && keyCount!=1)fail("SQLite 自增字段必须是唯一的 INTEGER 主键");
    QStringList cols;bool inlineKey=false;for(const auto& c:after.columns){cols<<columnSql(c,p.driver);inlineKey|=p.driver==K::SQLite && c.autoIncrement;}
    auto keys=primary(after);for(auto& key:keys)key=tableDdlIdentifier(key,p.driver);
    const bool argoRowKey=p.driver==K::ArgoDb && (after.engine.isEmpty() || after.engine=="HOLODESK");
    if(!keys.isEmpty() && !inlineKey && !argoRowKey)cols<<(after.primaryKeyName.isEmpty()?QString{}:"CONSTRAINT "+tableDdlIdentifier(after.primaryKeyName,p.driver)+" ")+(p.driver==K::Dameng?"NOT CLUSTER ":"")+"PRIMARY KEY ("+keys.join(", ")+")"+
        (usesHiveFieldDdl(p.driver) ? " DISABLE NOVALIDATE" : "");
    QString suffix;
    QString accessMethod;
    if (p.driver==K::TdSql) suffix=tdSqlTableSuffix(after);
    else if (p.driver==K::GoldenDb) suffix=goldenDbTableSuffix(after);
    else if (p.driver==K::Cloudberry) {
        if (after.exists && !after.cloudberryDistribution.isEmpty()) {
            const auto placement=design::tokens(after.cloudberryDistribution,K::Cloudberry);
            if (placement.size()<2 || placement.front().text!="DISTRIBUTED" ||
                std::any_of(placement.cbegin(),placement.cend(),[](const auto& token){
                    return token.text==";" || token.kind==sql::TokenKind::Comment;
                }))
                fail("Cloudberry 表分布定义不完整。");
            suffix=" "+after.cloudberryDistribution;
        } else if (!keys.isEmpty()) {
            suffix=" DISTRIBUTED BY ("+keys.join(", ")+")";
        }
        if (after.exists && !after.engine.isEmpty()) accessMethod=" USING "+tableDdlIdentifier(after.engine,p.driver);
    }
    cols<<tableConstraints(p,after);
    const bool hybrid=p.driver==K::Snowflake && after.node.tableProperties.value("snowflakeHybrid").toBool();
    if (hybrid && keys.isEmpty()) fail("Snowflake 混合表需要主键。");
    const auto prefix=hybrid ? "CREATE HYBRID TABLE " : p.driver==K::SapHana && after.engine=="ROW"
        ? "CREATE ROW TABLE " : "CREATE TABLE ";
    return QString(prefix)+tableDdlName(p,after.node)+" (\n    "+cols.join(",\n    ")+"\n)"+
        accessMethod+tableOptionsSql(p,after)+suffix;
}
namespace {
QString genericJdbcDesignIdentifier(const QString& name,K dialect) {
    const auto length=dialect==K::PostgreSQL ? name.toUtf8().size() : name.size();
    if (name.trimmed().isEmpty() || length>(dialect==K::PostgreSQL ? 63 : 128) ||
        std::any_of(name.cbegin(),name.cend(),[](QChar ch){ return ch.category()==QChar::Other_Control; }))
        fail("JDBC 表设计需要未截断的有效标识符。");
    return quoteIdentifier(name,dialect);
}

QString genericJdbcDesignRelation(const CatalogNode& node,K dialect) {
    return genericJdbcDesignIdentifier(node.schema,dialect)+'.'+genericJdbcDesignIdentifier(node.object,dialect);
}

QStringList genericJdbcTableChangeSql(const TableDefinition& before,const TableDefinition& draft) {
    if (!before.exists || !before.detailsLoaded)
        fail("请先读取现有 JDBC 表的完整字段。");
    const auto dialect=genericJdbcTableDesignDialect(before.node);
    if (dialect==K::Unknown || isSystemCatalogNode(dialect,before.node))
        fail("此 JDBC 产品、版本或对象不支持表设计。");
    auto comparable=draft;
    comparable.columns=before.columns;
    if (draft.node.database!=before.node.database || draft.node.schema!=before.node.schema ||
        draft.node.object!=before.node.object || draft.node.kind!=before.node.kind ||
        !sameTableStructure(comparable,before) || draft.columns.size()<before.columns.size())
        fail("JDBC 表设计支持追加普通字段，以及修改普通字段的名称、默认值或非空性。");
    const auto table=genericJdbcDesignRelation(before.node,dialect);
    const auto alter=QString("ALTER TABLE ")+(dialect==K::PostgreSQL ? "ONLY " : "")+table;
    QStringList changes;
    QSet<QString> fieldNames;
    for (qsizetype i=0;i<draft.columns.size();++i) {
        const auto& field=draft.columns[i];
        if (fieldNames.contains(field.name)) fail("字段名称重复："+field.name);
        fieldNames.insert(field.name);
        if (i>=before.columns.size()) {
            if (!field.originalName.isEmpty() || field.primaryKey || field.autoIncrement ||
                !field.comment.isEmpty() || !field.attributes.isEmpty() || !field.collation.isEmpty() ||
                !field.generatedExpression.isEmpty() || !field.generation.isEmpty() ||
                !field.defaultConstraint.isEmpty() || !field.protectedReason.isEmpty())
                fail("JDBC 表设计只追加普通字段。");
            const auto name=genericJdbcDesignIdentifier(field.name,dialect);
            validate(field,dialect);
            const auto type=design::tokens(field.type,dialect);
            for (const auto& token:type) {
                if (token.kind==sql::TokenKind::Word &&
                    QStringList{"AFTER","BEFORE","FIRST","USING","VISIBLE","INVISIBLE","ON","UPDATE","AS",
                                "CONSTRAINT","UNIQUE","PRIMARY","CHECK","REFERENCES","NOT","NULL","DEFAULT"}.contains(token.text.toUpper()))
                    fail("字段类型栏只允许填写一个数据类型。");
            }
            const auto value=field.defaultExpression.trimmed();
            if (!value.isEmpty())
                for (const auto& token:design::tokens(value,dialect))
                    if (token.kind==sql::TokenKind::Word &&
                        QStringList{"AFTER","BEFORE","FIRST","USING","VISIBLE","INVISIBLE","ON",
                                    "CHECK","CONSTRAINT","REFERENCES","ADD","ALTER","DROP","RENAME","SET"}.contains(token.text.toUpper()))
                        fail("字段默认值须使用单个表达式。");
            auto definition=name+' '+field.type.trimmed();
            if (!value.isEmpty()) definition+=" DEFAULT "+(dialect==K::HsqlDb ? value : "("+value+")");
            definition+=field.nullable ? " NULL" : " NOT NULL";
            changes<<alter+" ADD COLUMN "+definition;
            continue;
        }
        const auto& old=before.columns[i];
        auto unchanged=field;
        unchanged.name=old.name;
        unchanged.defaultExpression=old.defaultExpression;
        unchanged.nullable=old.nullable;
        if (unchanged!=old) fail("JDBC 表设计无法修改此字段的其他属性或顺序。");
        if (field==old) continue;
        if (old.primaryKey || old.autoIncrement || !old.protectedReason.isEmpty())
            fail("主键、标识或生成字段的属性受保护。");
        const auto name=genericJdbcDesignIdentifier(old.name,dialect);
        const auto column=alter+" ALTER COLUMN "+name;
        if (field.name!=old.name) {
            const auto next=genericJdbcDesignIdentifier(field.name,dialect);
            changes<<(dialect==K::PostgreSQL ? alter+" RENAME COLUMN "+name+" TO "+next : column+" RENAME TO "+next);
        }
        if (field.defaultExpression!=old.defaultExpression) {
            const auto value=field.defaultExpression.trimmed();
            auto expressionField=field;
            expressionField.type="INT";
            validate(expressionField,dialect);
            if (!value.isEmpty()) {
                // Delimit the free-form expression wherever the native grammar allows it.
                if (dialect!=K::HsqlDb) changes<<column+" SET DEFAULT ("+value+")";
                else {
                    auto tokens=design::tokens(value,dialect);
                    for (const auto& token:tokens) {
                        if (token.kind==sql::TokenKind::Word &&
                            QStringList{"ADD","ALTER","DROP","RENAME","SET","CHECK","CONSTRAINT","REFERENCES","SELECT",
                                        "INSERT","UPDATE","DELETE","MERGE","GRANT","REVOKE"}.contains(token.text.toUpper()))
                            fail("HyperSQL 默认值须使用原生默认表达式。");
                    }
                    changes<<column+" SET DEFAULT "+value;
                }
            } else changes<<column+" DROP DEFAULT";
        }
        if (field.nullable!=old.nullable)
            changes<<column+(field.nullable ? (dialect==K::PostgreSQL ? " DROP NOT NULL" : " SET NULL") : " SET NOT NULL");
    }
    if (changes.size()>1) fail("自定义 JDBC 表结构每次保存一项修改，请先保存当前修改。");
    return changes;
}

QString genericJdbcPostgresTableId(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto found=db.executeBound(
        "SELECT c.oid::text FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname=? AND c.relname=? AND c.relkind='r' AND c.relpersistence='p' "
        "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_inherits i WHERE i.inhrelid=c.oid OR i.inhparent=c.oid)",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (found.cancelled || cancel->load()) fail("JDBC 表身份读取已停止。");
    if (!found.error.isEmpty()) fail(found.error);
    if (found.truncated || found.cellTruncated || found.rows.size()!=1) return {};
    return found.rows.front().value(0).toString();
}

bool genericJdbcHyperSqlBaseTable(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto found=db.executeBound(
        "SELECT t.TABLE_NAME FROM INFORMATION_SCHEMA.TABLES t WHERE t.TABLE_CATALOG=? "
        "AND t.TABLE_SCHEMA=? AND t.TABLE_NAME=? AND t.TABLE_TYPE='BASE TABLE' "
        "AND NOT EXISTS (SELECT 1 FROM INFORMATION_SCHEMA.PERIODS p WHERE p.TABLE_CATALOG=t.TABLE_CATALOG "
        "AND p.TABLE_SCHEMA=t.TABLE_SCHEMA AND p.TABLE_NAME=t.TABLE_NAME)",
        {node.database,node.schema,node.object},{2,8192,1024},cancel);
    if (found.cancelled || cancel->load()) fail("JDBC 表身份读取已停止。");
    if (!found.error.isEmpty()) fail(found.error);
    return !found.truncated && !found.cellTruncated && found.rows.size()==1;
}

TableDesignResult applyGenericJdbcTableChanges(const ConnectionProfile& profile,const TableDefinition& before,
                                              const TableDefinition& draft,const Cancellation& cancel) {
    TableDesignResult result;
    result.definition=before;
    std::unique_ptr<Database> db;
    bool inTransaction=false, commitAttempted=false, submitted=false;
    try {
        if (profile.readOnly || profile.http.enabled) fail("此连接不允许保存 JDBC 表结构。");
        if (cancel->load()) {result.cancelled=true;return result;}
        const auto statements=genericJdbcTableChangeSql(before,draft);
        if (statements.isEmpty()) return result;
        const auto dialect=genericJdbcTableDesignDialect(before.node);
        auto connection=profile;
        connection.advanced.initialSql.clear();
        db=connectDatabase(connection);
        const auto names=readGenericJdbcNames(*db,cancel);
        if (!names.writable || !names.usesSchema || names.quote!="\"" || names.catalog!=before.node.database ||
            names.product.compare(before.node.tableProperties.value("jdbcTableDesignProduct").toString(),Qt::CaseInsensitive)!=0)
            fail("JDBC 会话的目录范围或产品已变化。");
        if (dialect==K::PostgreSQL) {
            const auto id=genericJdbcPostgresTableId(*db,before.node,cancel);
            if (id.isEmpty() || id!=before.node.key) fail("PostgreSQL 表身份已变化，请重新读取。");
            const auto tx=db->transaction(TransactionAction::Begin,cancel);
            if (tx.cancelled || cancel->load()) fail("操作已停止");
            if (!tx.error.isEmpty()) fail(tx.error);
            inTransaction=true;
            checked(*db,"SET LOCAL lock_timeout = '5s'",cancel);
            checked(*db,"LOCK TABLE ONLY "+genericJdbcDesignRelation(before.node,dialect)+" IN ACCESS EXCLUSIVE MODE",cancel);
            if (genericJdbcPostgresTableId(*db,before.node,cancel)!=id)
                fail("PostgreSQL 表身份已变化，请重新读取。");
        } else if (dialect==K::H2 && !h2WritableBaseTable(*db,before.node,cancel)) {
            fail("H2 目标无法确认为普通持久表。");
        } else if (dialect==K::HsqlDb && !genericJdbcHyperSqlBaseTable(*db,before.node,cancel)) {
            fail("HyperSQL 目标无法确认为普通非时态表。");
        }
        const auto current=readGenericJdbcTable(*db,before.node,cancel,true);
        if (genericJdbcTableDesignDialect(current.node)!=dialect || !sameTableStructure(current,before))
            fail("JDBC 产品能力或表字段已变化，请重新读取。");
        if (cancel->load()) {result.cancelled=true;fail("操作已停止");}
        submitted=true;
        const auto executed=db->execute(statements.front(),{},cancel);
        if (executed.cancelled || cancel->load()) fail("操作已停止");
        if (!executed.error.isEmpty()) {
            // Auto-committing DDL can lose its acknowledgement after the server applies it.
            fail(executed.error);
        }
        result.appliedStatements=1;
        if (inTransaction) {
            commitAttempted=true;
            const auto commit=db->transaction(TransactionAction::Commit,cancel);
            if (commit.cancelled || cancel->load()) fail("操作已停止");
            if (!commit.error.isEmpty()) fail(commit.error);
            inTransaction=false;
        }
        result.definition=draft;
        try {
            result.definition=readTableDefinition(*db,connection,before.node,cancel,true);
        } catch (const std::exception& error) {
            result.refreshError=QString::fromUtf8(error.what());
            result.definition.detailsLoaded=false;
            for (auto& column:result.definition.columns) column.originalName=column.name;
        }
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        if (inTransaction) {
            try {
                const auto rollback=db->transaction(TransactionAction::Rollback,cancellation());
                result.rolledBack=!commitAttempted && !rollback.cancelled && rollback.error.isEmpty();
            } catch (...) {}
        }
        result.partial=commitAttempted || (!inTransaction && submitted);
        if (result.partial) result.definition.detailsLoaded=false;
    }
    return result;
}
}

QStringList tableChangeSql(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& input) {
    if (p.driver==K::OceanBase && before.exists) {
        const auto view = before.node.tableProperties.value("oceanbaseContainerView").toString();
        if (!view.isEmpty())
            fail(QString("此表是物化视图 %1 的内部容器。可查看结构，修改字段或约束请使用其普通基表。").arg(view));
    }
    if (isGenericJdbc(p.driver)) return genericJdbcTableChangeSql(before,input);
    if (usesInformixObjectCatalog(p.driver)) {
        const auto kind=p.driver;
        if (!before.exists || before.node.key.isEmpty() || input.node.schema.isEmpty() ||
            before.node.database!=input.node.database || before.node.schema!=input.node.schema ||
            before.node.object!=input.node.object || input.columns.isEmpty() ||
            before.objects!=input.objects || before.comment!=input.comment ||
            before.engine!=input.engine || before.charset!=input.charset || before.collation!=input.collation ||
            before.rowFormat!=input.rowFormat || before.tablespace!=input.tablespace ||
            before.primaryKeyName!=input.primaryKeyName || primary(before)!=primary(input,true))
            fail("Informix 表设计支持普通事务表的字段编辑，主键、表选项和其他约束请使用原生 SQL。");
        const auto table=tableQualifiedName(p,before.node);
        const auto alter="ALTER TABLE "+table;
        QStringList statements;
        QSet<QString> names;
        QSet<QString> originals;
        for (const auto& field : input.columns) {
            if (names.contains(field.name)) fail("字段名称重复："+field.name);
            names.insert(field.name);
            if (!field.originalName.isEmpty()) {
                if (originals.contains(field.originalName)) fail("原字段来源重复。");
                originals.insert(field.originalName);
            }
            if (!field.originalName.isEmpty() &&
                std::none_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& old){return old.name==field.originalName;}))
                fail("字段来源已变化，请重新读取表。");
        }
        for (const auto& old : before.columns) {
            if (!originals.contains(old.name)) {
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                statements<<alter+" DROP ("+quoteIdentifier(old.name,kind)+")";
            }
        }
        const auto fieldSql=[&](const TableColumn& field) {
            validate(field,kind);
            if (!informixScalarColumn(field) || field.autoIncrement || !field.attributes.isEmpty() ||
                !field.comment.isEmpty() || !field.collation.isEmpty() || !field.generatedExpression.isEmpty())
                fail("此 Informix 字段属性需要使用原生 SQL。");
            return quoteIdentifier(field.name,kind)+" "+field.type+
                (field.defaultExpression.isEmpty()?QString{}:" DEFAULT "+field.defaultExpression)+
                (field.nullable?QString{}:QString(" NOT NULL"));
        };
        QStringList order;
        for (const auto& field : input.columns) {
            if (field.originalName.isEmpty()) {
                statements<<alter+" ADD ("+fieldSql(field)+")";
                continue;
            }
            order<<field.originalName;
            const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& candidate){return candidate.name==field.originalName;});
            if (old->name!=field.name || !sameProperties(*old,field)) {
                if (!old->protectedReason.isEmpty()) fail(old->protectedReason);
                if (old->name!=field.name && originals.contains(field.name))
                    fail("请先将冲突的字段重命名为临时名称。");
                if (old->name!=field.name)
                    statements<<"RENAME COLUMN "+table+"."+quoteIdentifier(old->name,kind)+" TO "+quoteIdentifier(field.name,kind);
                if (!sameProperties(*old,field)) {
                    if (old->nullable!=field.nullable || (field.defaultExpression.isEmpty() && !old->defaultExpression.isEmpty()))
                        fail("请通过原生 SQL 修改此字段的空值约束或移除默认值。");
                    statements<<alter+" MODIFY ("+fieldSql(field)+")";
                }
            }
        }
        QStringList priorOrder;
        for (const auto& field : before.columns)
            if (originals.contains(field.name)) priorOrder<<field.name;
        if (order!=priorOrder) fail("Informix 已有字段的顺序请通过原生 SQL 调整。");
        return statements;
    }
    if (p.driver==K::KwDb && (kwdbTimeSeries(before.node) || kwdbTimeSeries(input.node)))
        return kwdbTimeSeriesTableSql(before,input);
    if (isTrinoFamily(p.driver)) {
        const auto& node = input.node;
        if (node.kind!="table" || node.database.isEmpty() || node.schema.isEmpty() ||
            node.object.trimmed().isEmpty() || node.schema.compare("system",Qt::CaseInsensitive)==0 ||
            isSystemCatalogNode(p.driver,node) || input.columns.isEmpty())
            fail("请选择用户表并填写至少一个字段。");
        if (before.exists && (before.node.database!=node.database || before.node.schema!=node.schema ||
            before.node.object!=node.object || before.rawSql.isEmpty()))
            fail("已有表设计需要原始结构和同一 Catalog、Schema、表名。");
        if (!input.objects.isEmpty() || !input.primaryKeyName.isEmpty() ||
            !input.engine.isEmpty() || !input.charset.isEmpty() || !input.collation.isEmpty() ||
            !input.tablespace.isEmpty() || !input.rowFormat.isEmpty() || input.withoutRowid)
            fail("连接器专用属性和约束请通过原生 SQL 管理。");
        const auto name = tableQualifiedName(p,node);
        const auto alter = "ALTER TABLE "+name+" ";
        QStringList statements, columns, originalOrder;
        QSet<QString> uniqueNames, originalNames;
        for (const auto& field : input.columns) {
            validate(field,p.driver);
            const auto folded = field.name.toCaseFolded();
            if (uniqueNames.contains(folded) || field.primaryKey || field.autoIncrement ||
                (!before.exists && !field.defaultExpression.isEmpty()) || !field.generatedExpression.isEmpty() ||
                !field.collation.isEmpty() || !field.attributes.isEmpty())
                fail("字段名重复或包含通用设计器不支持的属性。");
            uniqueNames.insert(folded);
            auto ddl = columnSql(field,p.driver,false);
            if (!field.comment.isEmpty()) ddl += " COMMENT " + literal(field.comment,p.driver);
            if (!before.exists) { columns << ddl; continue; }
            if (field.originalName.isEmpty()) {
                if (!field.defaultExpression.isEmpty()) fail("为新字段设置默认值请使用连接器原生 SQL。");
                statements << alter+"ADD COLUMN "+ddl;
                continue;
            }
            const auto old = std::find_if(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& candidate) { return candidate.name==field.originalName; });
            if (old==before.columns.cend() || originalNames.contains(old->name))
                fail("字段来源已变化，请重新读取。");
            originalNames.insert(old->name);
            originalOrder << old->name;
            const auto oldName=quoteIdentifier(old->name,p.driver);
            if (field.name!=old->name) statements << alter+"RENAME COLUMN "+oldName+" TO "+quoteIdentifier(field.name,p.driver);
            if (field.type!=old->type) {
                if (p.driver==K::PrestoSql) fail("PrestoSQL 350 无法直接修改已有字段类型。");
                statements << alter+"ALTER COLUMN "+oldName+" SET DATA TYPE "+field.type;
            }
            if (field.defaultExpression!=old->defaultExpression) {
                if (p.driver==K::PrestoSql) fail("PrestoSQL 350 无法修改已有字段默认值。");
                statements << alter+"ALTER COLUMN "+oldName+(field.defaultExpression.isEmpty()?
                    QString(" DROP DEFAULT") : " SET DEFAULT "+field.defaultExpression);
            }
            if (field.nullable!=old->nullable) {
                if (p.driver==K::PrestoSql || !field.nullable) fail("为已有字段添加 NOT NULL 请使用连接器原生 SQL。");
                statements << alter+"ALTER COLUMN "+oldName+" DROP NOT NULL";
            }
            if (field.comment!=old->comment)
                statements << "COMMENT ON COLUMN "+name+"."+oldName+" IS "+literal(field.comment,p.driver);
        }
        if (!before.exists)
            return {"CREATE TABLE "+name+" ("+columns.join(", ")+")"+
                (input.comment.isEmpty()?QString{}:" COMMENT "+literal(input.comment,p.driver))};
        QStringList kept;
        for (const auto& old : before.columns) {
            if (originalNames.contains(old.name)) kept << old.name;
            else statements << alter+"DROP COLUMN "+quoteIdentifier(old.name,p.driver);
        }
        if (kept!=originalOrder) fail("调整已有字段顺序请使用连接器原生 SQL。");
        if (input.comment!=before.comment)
            statements << "COMMENT ON TABLE "+name+" IS "+literal(input.comment,p.driver);
        if (statements.size()>1) fail("连接器 DDL 可能独立提交。请每次保存一项变更。");
        return statements;
    }
    if (isInterSystems(p.driver)) return interSystemsTableChanges(p,before,input);
    if (p.driver==K::Materialize) return materializeTableChanges(p,before,input);
    if (p.driver==K::RisingWave) return risingWaveTableChanges(p,before,input);
    if (p.driver==K::QuestDb) return questDbTableChanges(before,input);
    if (p.driver==K::Tdengine) return tdengineTableChanges(before,input);
    if (p.driver==K::IoTDb && p.iotdbTable) return iotdbTableChanges(before,input);
    if (p.driver==K::CnosDb) return cnosDbTableChanges(before,input);
    if (p.driver==K::Ignite3) return ignite3TableChanges(before,input);
    if (p.driver==K::Ignite2) return ignite2TableChanges(before,input);
    if (p.driver==K::Dremio) return dremioTableChanges(before,input);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcTableChanges(p,before,input);
    if (hasOlapWorkbench(p.driver)) return olapTableChanges(p,before,input);
    if (p.driver==K::Databend) return databendTableChanges(p,before,input);
    if (p.driver==K::ClickHouse) return clickHouseTableChanges(p,before,input);
    if (p.driver==K::BigQuery) return bigQueryTableChanges(p,before,input);
    if (isSpanner(p.driver)) return spannerTableChanges(p,before,input);
    if (p.driver==K::SapHana) {
        const auto kind=p.driver;
        if (input.node.schema.isEmpty() || input.node.object.trimmed().isEmpty() || input.columns.isEmpty() ||
            isSystemCatalogNode(kind,input.node)) fail("请选择用户 Schema 并填写表名和字段。");
        const auto table=tableQualifiedName(p,input.node);
        const auto alter="ALTER TABLE "+table+" ";
        QSet<QString> uniqueNames,sourceNames;
        for (const auto& field : input.columns) {
            if (uniqueNames.contains(field.name)) fail("字段名重复："+field.name);
            uniqueNames.insert(field.name);
            if (!field.originalName.isEmpty()) {
                if (sourceNames.contains(field.originalName) || std::none_of(before.columns.cbegin(),before.columns.cend(),
                     [&](const auto& original) { return original.name==field.originalName; }))
                    fail("字段来源已变化，请重新读取表。");
                sourceNames.insert(field.originalName);
            }
            if (!before.exists || field.originalName.isEmpty()) validate(field,kind);
        }
        if (!before.exists) return QStringList{createTableSql(p,input)}+
            tableObjectCreates(p,{},input)+tablePropertySql(p,{},input);
        if (table!=tableQualifiedName(p,before.node) || before.engine!=input.engine)
            fail("表名或存储布局需要单独修改。");
        auto commands=tableObjectDrops(p,before,input);
        const auto previousKeys=primary(before);
        const auto nextKeys=primary(input);
        const bool keysChanged=primary(input,true)!=previousKeys || before.primaryKeyName!=input.primaryKeyName;
        if (keysChanged && !previousKeys.isEmpty()) commands<<alter+"DROP PRIMARY KEY";
        for (const auto& old : before.columns) {
            const auto field=std::find_if(input.columns.cbegin(),input.columns.cend(),[&](const auto& candidate) {
                return candidate.originalName==old.name;
            });
            const auto column=quoteIdentifier(old.name,kind);
            if (field==input.columns.cend()) {
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                commands<<alter+"DROP ("+column+")";
            } else if (old!=*field) {
                auto modified=*field;
                modified.comment=old.comment;
                modified.primaryKey=old.primaryKey;
                if (modified==old) continue;
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                if (old.autoIncrement!=field->autoIncrement || old.generatedExpression!=field->generatedExpression ||
                    old.collation!=field->collation || old.attributes!=field->attributes)
                    fail("已有生成、标识及排序规则需要通过原生 SQL 修改。");
                validate(*field,kind);
                if (old.name!=field->name)
                    commands<<"RENAME COLUMN "+table+"."+column+" TO "+quoteIdentifier(field->name,kind);
                if (old.type!=field->type || old.nullable!=field->nullable || old.defaultExpression!=field->defaultExpression) {
                    auto definition=*field;
                    if (definition.defaultExpression.isEmpty() && !old.defaultExpression.isEmpty()) definition.defaultExpression="NULL";
                    commands<<alter+"ALTER ("+columnSql(definition,kind,false)+")";
                }
            }
        }
        for (const auto& field : input.columns)
            if (field.originalName.isEmpty()) commands<<alter+"ADD ("+columnSql(field,kind,false)+")";
        if (keysChanged && !nextKeys.isEmpty()) {
            QStringList keys;
            for (const auto& key : nextKeys) keys<<quoteIdentifier(key,kind);
            commands<<alter+"ADD "+(input.primaryKeyName.isEmpty()?QString{}:"CONSTRAINT "+
                quoteIdentifier(input.primaryKeyName,kind)+" ")+"PRIMARY KEY ("+keys.join(", ")+")";
        }
        return commands+tableObjectCreates(p,before,input)+tablePropertySql(p,before,input);
    }
    if (p.driver==K::ManticoreSearch) return manticoreTableChanges(before,input);
    if (p.driver==K::Access) return accessTableChanges(before,input);
    auto after=input;
    if(mysql(p.driver) && before.exists){QMap<QString,QString> names;for(const auto& c:after.columns)if(!c.originalName.isEmpty() && c.name!=c.originalName)names[c.originalName]=c.name;
        for(auto& o:after.objects){auto old=std::find_if(before.objects.begin(),before.objects.end(),[&](const auto& a){return a.kind==o.kind && a.name==o.originalName;});if(old==before.objects.end())continue;
            if(o.kind==TableObjectKind::Check && o.expression==old->expression){o.expression=design::renameIdentifiers(o.expression,names,p.driver);if(o.expression!=old->expression)o.sql.clear();}
            if(o.kind==TableObjectKind::ForeignKey && o.columns==old->columns)for(auto& column:o.columns)if(names.contains(column))column=names[column];
        }
    }
    const auto k=p.driver;const auto table=tableDdlName(p,after.node);QStringList statements;QSet<QString> names,origins;
    if (k == K::TdSql) validateTdSqlTableDesign(before,after);
    if (k == K::GoldenDb) validateGoldenDbTableDesign(before,after);
    if(after.node.object.trimmed().isEmpty() || after.node.object.contains(QChar::Null))fail("请填写表名");
    if(after.columns.isEmpty())fail("至少需要一个字段");
    if(after.columns.size()>512)fail("表设计最多支持 512 个字段");
    const bool exactNames = usesPostgresTableDesignJdbc(k) || isDistributedPostgres(k) || k==K::Db2 || k==K::Firebird || k==K::OceanBaseOracle || k==K::YashanDb || k==K::Snowflake;
    for(const auto& c:after.columns) {
        auto name=exactNames ? c.name : c.name.toCaseFolded();if(names.contains(name))fail("字段名重复："+c.name);names.insert(name);
        if(!c.originalName.isEmpty()){if(origins.contains(c.originalName))fail("字段来源重复");origins.insert(c.originalName);}
        auto old=std::find_if(before.columns.begin(),before.columns.end(),[&](auto a){return a.name==c.originalName;});
        if(!c.originalName.isEmpty() && old==before.columns.end())fail("字段来源不在原始表结构中，请重新读取");
        if(old==before.columns.end() || old->name!=c.name || !sameProperties(*old,c))validate(c,k);
    }
    if (k==K::Impala) {
        const bool kudu=after.engine=="KUDU";
        if (!after.objects.isEmpty()) fail("此 Impala 表设计仅支持 Kudu 主键和存储属性。");
        if (kudu==primary(after).isEmpty()) fail(kudu ? "请为 Kudu 表选择主键字段。" : "Impala 此存储格式不支持主键。");
        if (!kudu) {
            for (const auto& column:after.columns)
                if (!column.defaultExpression.isEmpty() || (!column.nullable && after.engine!="ICEBERG"))
                    fail("Impala 的字段默认值适用于 Kudu 表。NOT NULL 需要受支持的存储格式。");
        }
    }
    if (usesSparkObjectDialect(k)) {
        if (!primary(after).isEmpty()) fail("Spark 的当前表设计不支持声明关系主键。");
        const auto format=after.engine.isEmpty() ? QString("PARQUET") : after.engine;
        for (const auto& object:after.objects) {
            if (object.kind!=TableObjectKind::Check || format!="DELTA")
                fail("Spark 表设计支持 Delta 的 CHECK 约束。");
        }
    }
    if((usesJdbcCatalog(k) || usesVerifiedJdbcBaseTables(k)) && !hasJdbcTableObjects(k) && (before.objects!=after.objects || before.comment!=after.comment))
        fail("此 JDBC 驱动的表设计支持字段和主键。其他表对象请用 SQL 修改。");
    if (!before.exists) {
        TableDefinition empty;
        QStringList creation{createTableSql(p,after)};
        if (p.driver == K::TimescaleDb && after.node.tableProperties.value("timescaleHypertableDraft").toBool())
            creation << timescaleNewHypertableSql(after,after.node.tableProperties.value("timescaleExtensionSchema").toString());
        return creation + tableObjectCreates(p,empty,after) + tablePropertySql(p,empty,after);
    }
    if(k==K::SQLite && requiresSqliteRebuild(before,after))return sqliteRebuildSql(p,before,after);
    statements=tableObjectDrops(p,before,after);
    if(before.node.object!=after.node.object || before.node.schema!=after.node.schema || before.node.database!=after.node.database)fail("修改页的表与数据库不可更改");
    if (k==K::Impala) {
        const bool kudu=before.engine=="KUDU";
        const auto alter="ALTER TABLE "+table;
        if (before.engine!=after.engine || primary(before)!=primary(after))
            fail("Impala 不支持在现有表上更换存储提供方或 Kudu 主键。");
        if (design::existingColumnOrder(before,after)!=design::columnOrder(after))
            fail("请使用 Impala 的原生迁移 SQL 调整列顺序。");
        const auto partitions=before.node.tableProperties.value("impalaPartitionColumns").toStringList();
        for (const auto& old:before.columns) {
            const auto found=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& field) {
                return field.originalName==old.name;
            });
            const auto identifier=tableDdlIdentifier(old.name,k);
            if (found==after.columns.cend()) {
                if (old.primaryKey || partitions.contains(old.name,Qt::CaseInsensitive))
                    fail("Impala 主键和分区字段需要使用原生迁移。");
                statements<<alter+" DROP COLUMN "+identifier;
                continue;
            }
            if (found->name==old.name && sameProperties(*found,old)) continue;
            if (partitions.contains(old.name,Qt::CaseInsensitive)) fail("Impala 分区字段需要使用原生迁移。");
            if (kudu && (found->type.compare(old.type,Qt::CaseInsensitive)!=0 || found->nullable!=old.nullable))
                fail("Kudu 现有字段不能改变类型或可空性。");
            if (found->name!=old.name && std::any_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& other){
                return other.name.compare(found->name,Qt::CaseInsensitive)==0 && other.name!=old.name;
            })) fail("Impala 目标字段名已经存在。");
            const auto current=tableDdlIdentifier(found->name,k);
            if (found->name!=old.name || found->type.compare(old.type,Qt::CaseInsensitive)!=0 ||
                found->comment!=old.comment || found->nullable!=old.nullable) {
                auto structural=*found;
                structural.defaultExpression=old.defaultExpression;
                statements<<alter+" CHANGE "+identifier+' '+columnSql(structural,k);
            }
            if (kudu && found->defaultExpression!=old.defaultExpression)
                statements<<alter+" ALTER COLUMN "+current+(found->defaultExpression.isEmpty()
                    ? " DROP DEFAULT" : " SET DEFAULT "+found->defaultExpression);
        }
        for (const auto& field:after.columns)
            if (field.originalName.isEmpty()) statements<<alter+" ADD COLUMNS ("+columnSql(field,k)+")";
        return statements+tablePropertySql(p,before,after);
    }
    if (usesSparkObjectDialect(k)) {
        const auto alter="ALTER TABLE "+table;
        const auto desired=design::columnOrder(after);
        auto existing=design::existingColumnOrder(before,after);
        const auto partitions=before.node.tableProperties.value("sparkPartitionColumns").toStringList();
        for (const auto& old:before.columns) {
            const auto found=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& field) {
                return field.originalName==old.name;
            });
            const auto name=tableDdlIdentifier(old.name,k);
            if (found==after.columns.cend()) {
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                if (partitions.contains(old.name)) fail("请使用 Spark 原生迁移 SQL 移除分区字段。");
                statements<<alter+" DROP COLUMN "+name;
                continue;
            }
            if (found->name==old.name && sameProperties(*found,old)) continue;
            if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
            if (partitions.contains(old.name) && (old.name!=found->name || old.type!=found->type))
                fail("请使用 Spark 原生迁移 SQL 变更分区字段。");
            const auto target=tableDdlIdentifier(found->name,k);
            if (found->name!=old.name) {
                if (std::any_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& other) {
                    return other.name.compare(found->name,Qt::CaseInsensitive)==0 && other.name!=old.name;
                })) fail("Spark 重命名目标字段已存在。");
                statements<<alter+" RENAME COLUMN "+name+" TO "+target;
            }
            const auto change=alter+" ALTER COLUMN "+target;
            if (old.type.compare(found->type,Qt::CaseInsensitive)!=0)
                statements<<change+" TYPE "+found->type;
            if (old.nullable!=found->nullable)
                statements<<change+(found->nullable ? " DROP NOT NULL" : " SET NOT NULL");
            if (old.defaultExpression!=found->defaultExpression)
                statements<<change+(found->defaultExpression.isEmpty() ? " DROP DEFAULT" : " SET DEFAULT "+found->defaultExpression);
            if (old.comment!=found->comment)
                statements<<change+" COMMENT "+hiveSqlLiteral(found->comment);
        }
        for (const auto& field:after.columns)
            if (field.originalName.isEmpty()) statements<<alter+" ADD COLUMNS ("+columnSql(field,k)+")";
        for (int i=0;i<desired.size();++i) {
            const auto position=existing.indexOf(desired[i]);
            if (i==position) continue;
            statements<<alter+" ALTER COLUMN "+tableDdlIdentifier(desired[i],k)+
                (i ? " AFTER "+tableDdlIdentifier(desired[i-1],k) : " FIRST");
            existing.move(position,i);
        }
        return statements+tableObjectCreates(p,before,after)+tablePropertySql(p,before,after);
    }
    if(!mysql(k) && k!=K::SQLite && k!=K::DatabricksSql && !usesHiveFieldDdl(k) && design::existingColumnOrder(before,after)!=design::columnOrder(after))fail("该引擎不支持原地修改字段顺序");
    // Renames must not collide with a still-existing column in the operation order.
    for(auto c:after.columns)if(!c.originalName.isEmpty() && c.originalName!=c.name)
        for(auto old:before.columns)if(old.name.compare(c.name,exactNames ? Qt::CaseSensitive : Qt::CaseInsensitive)==0)fail("重命名的目标字段名已存在，请分次修改");
    // Existing primary keys, identity, generated fields and dependencies need richer editors.
    const auto existingPrimary = primary(before);
    QSet<QString> hiveRemoved;
    if (usesHiveFieldDdl(k)) {
        for (const auto& field:before.columns)
            if (!origins.contains(field.name)) hiveRemoved.insert(field.name);
        if (!hiveRemoved.isEmpty()) {
            const auto partitions=before.node.tableProperties.value("hivePartitionColumns").toStringList();
            const auto buckets=before.node.tableProperties.value("hiveBucketColumns").toStringList();
            const bool nativeDelete=usesTranswarpWarehouse(k) &&
                QStringList{"HOLODESK","HYPERDRIVE","ESDRIVE","SEARCH"}.contains(before.engine);
            if (nativeDelete) {
                for (const auto& field:before.columns) {
                    if (!hiveRemoved.contains(field.name)) continue;
                    const bool indexed=std::any_of(before.objects.cbegin(),before.objects.cend(),[&](const auto& object) {
                        return object.kind==TableObjectKind::Index && object.columns.contains(field.name,Qt::CaseInsensitive);
                    });
                    if (field.primaryKey || indexed || partitions.contains(field.name,Qt::CaseInsensitive) ||
                        buckets.contains(field.name,Qt::CaseInsensitive)) fail("Inceptor 键字段需保留，请先迁移相关约束或索引。");
                    statements<<"ALTER TABLE "+table+" DELETE COLUMNS ("+tableDdlIdentifier(field.name,k)+")";
                }
            } else {
                const auto serde=before.node.tableProperties.value("serde library").toString().section('.',-1);
                const bool replaceable=usesTranswarpWarehouse(k) ?
                    QStringList{"TEXTFILE","ORC","TORC","PARQUET","SEQUENCEFILE"}.contains(before.engine) :
                    QStringList{"DynamicSerDe","MetadataTypedColumnsetSerDe","LazySimpleSerDe","ColumnarSerDe"}.contains(serde);
                if (!replaceable || !partitions.isEmpty())
                    fail("此 Hive 存储格式的字段删除需要通过原生迁移 SQL 处理。");
                QStringList definitions;
                bool removed=false;
                for (const auto& field:before.columns) {
                    if (hiveRemoved.contains(field.name)) { removed=true; continue; }
                    if (removed) fail("Hive 按文件列位置读取此表。只允许直接删除末尾字段。");
                    definitions<<tableDdlIdentifier(field.name,k)+" "+field.type+
                        (field.comment.isEmpty() ? QString{} : " COMMENT "+hiveSqlLiteral(field.comment));
                }
                if (definitions.isEmpty()) fail("请至少保留一个 Hive 原有字段。");
                if (!before.objects.isEmpty() || !before.primaryKeyName.isEmpty() ||
                    std::any_of(before.columns.cbegin(),before.columns.cend(),[](const auto& field) {
                        return !field.nullable || !field.defaultExpression.isEmpty();
                    })) fail("已有约束的 Hive 表请通过迁移 SQL 调整字段列表。");
                statements<<"ALTER TABLE "+table+" REPLACE COLUMNS ("+definitions.join(", ")+")"+(k==K::Hive?" RESTRICT":"");
            }
        }
    }
    const auto requestedPrimary = primary(after);
    const bool keyChanged = existingPrimary != primary(after,true);
    if (k==K::ArgoDb && before.engine=="HOLODESK" && keyChanged)
        fail("Holodesk Rowkey 在建表时确定。改变已有 Rowkey 需要迁移到新表。");
    if (k==K::Snowflake && before.node.tableProperties.value("snowflakeHybrid").toBool() && keyChanged)
        fail("Snowflake 混合表的主键只能在创建时定义。");
    const bool oceanBaseReplaceKey = k == K::OceanBaseOracle && keyChanged &&
        !existingPrimary.isEmpty() && !requestedPrimary.isEmpty();
    QStringList afterPrimaryChange;
    if (k == K::TiDB && keyChanged && !existingPrimary.isEmpty() &&
        before.node.tableProperties.value("tiDbPrimaryKeyType").toString() != "NONCLUSTERED")
        fail("TiDB 只支持原地修改或删除已确认的非聚集主键。");
    if (k == K::Dameng && keyChanged) {
        const auto source = design::tokens(before.rawSql, k);
        for (int i = 0; i + 2 < source.size(); ++i) {
            if (source[i].text.compare("CLUSTER", Qt::CaseInsensitive) == 0 &&
                source[i+1].text.compare("PRIMARY", Qt::CaseInsensitive) == 0 &&
                source[i+2].text.compare("KEY", Qt::CaseInsensitive) == 0 &&
                (i == 0 || source[i-1].text.compare("NOT", Qt::CaseInsensitive) != 0))
                fail("达梦不支持原地删除或替换聚集主键");
        }
    }
    const bool cockroachImplicitKey=(k==K::CockroachDb || k==K::KwDb) && keyChanged && requestedPrimary.isEmpty();
    if (cockroachImplicitKey) {
        if (before.primaryKeyName.isEmpty()) fail("请重新读取现有主键。");
        if (before.columns.size()!=after.columns.size() || before.objects!=after.objects)
            fail("请先单独保存 CockroachDB 显式主键的移除。");
        for (int i=0;i<before.columns.size();++i) {
            auto candidate=after.columns[i];
            candidate.primaryKey=before.columns[i].primaryKey;
            if (candidate!=before.columns[i]) fail("请先单独保存 CockroachDB 显式主键的移除。");
        }
    }
    const bool ysqlKeyChange=k==K::YugabyteDb && keyChanged;
    if (ysqlKeyChange) {
        if (before.node.tableProperties.value("partitionedTable").toBool())
            fail("分区表的主键请按分区规则管理。");
        if (before.columns.size()!=after.columns.size() || before.objects!=after.objects ||
            before.comment!=after.comment || before.tablespace!=after.tablespace)
            fail("请单独保存 YugabyteDB 主键变更。");
        QStringList changes, keys;
        QSet<QString> afterNames;
        for (int i=0;i<before.columns.size();++i) {
            auto candidate=after.columns[i];
            candidate.primaryKey=before.columns[i].primaryKey;
            if (after.columns[i].primaryKey) candidate.nullable=before.columns[i].nullable;
            if (candidate!=before.columns[i])
                fail("请先单独保存主键之外的字段变更。");
            afterNames.insert(candidate.name);
        }
        for (const auto& column:requestedPrimary) {
            if (!afterNames.contains(column)) fail("新主键字段必须已经存在。");
            keys << tableDdlIdentifier(column,k);
        }
        if (!existingPrimary.isEmpty()) {
            if (before.primaryKeyName.isEmpty()) fail("请重新读取主键名称。");
            changes << "DROP CONSTRAINT "+tableDdlIdentifier(before.primaryKeyName,k)+" RESTRICT";
        }
        if (!keys.isEmpty())
            changes << "ADD "+(before.primaryKeyName.isEmpty() ? QString{} :
                "CONSTRAINT "+tableDdlIdentifier(before.primaryKeyName,k)+" ")+"PRIMARY KEY ("+keys.join(", ")+")";
        return {"ALTER TABLE "+table+' '+changes.join(", ")};
    }
    const bool tiDbReplacePrimary = k==K::TiDB && keyChanged &&
        !existingPrimary.isEmpty() && !requestedPrimary.isEmpty();
    QStringList tiDbPrimaryGuards;
    if (tiDbReplacePrimary) {
        const auto qualifiedColumns = [&](const QStringList &keys) {
            QStringList quoted;
            for (const auto &key : keys) {
                const auto column = std::find_if(before.columns.cbegin(),before.columns.cend(),
                    [&](const auto &candidate) { return candidate.name == key; });
                const auto final = std::find_if(after.columns.cbegin(),after.columns.cend(),
                    [&](const auto &candidate) { return candidate.name == key; });
                if (column == before.columns.cend() || final == after.columns.cend() ||
                    column->nullable || final->nullable || column->type != final->type ||
                    final->originalName != key)
                    fail("请先保存 TiDB 主键列的变更，并将新旧主键列设为 NOT NULL，再替换主键。");
                quoted << tableDdlIdentifier(key,k);
            }
            return quoted.join(", ");
        };
        // TiDB rejects dropping and adding PRIMARY in one ALTER. Keep both
        // unique keys enforced while switching, including on a partial save.
        for (const auto &keys : {existingPrimary,requestedPrimary}) {
            const auto columns = qualifiedColumns(keys);
            const auto digest = QCryptographicHash::hash((table + columns).toUtf8(),
                                                         QCryptographicHash::Sha256).toHex().left(16);
            const auto index = tableDdlIdentifier("quesail_primary_" + QString::fromLatin1(digest),k);
            if (!tiDbPrimaryGuards.contains(index)) {
                statements << "CREATE UNIQUE INDEX " + index + " ON " + table + " (" + columns + ")";
                tiDbPrimaryGuards << index;
            }
        }
    }
    if (k==K::Derby && keyChanged && !existingPrimary.isEmpty() &&
        before.node.tableProperties.value("derbyPkState").toString()!="E")
        fail("请通过 Derby 原生 SQL 修改具有额外约束属性的主键。");
    if(keyChanged && !existingPrimary.isEmpty() && k!=K::CockroachDb && k!=K::KwDb && !oceanBaseReplaceKey){
        if(k==K::DuckDb)fail("DuckDB 支持添加主键。替换或删除已有主键需要重建表。");
        if (tiDbReplacePrimary) afterPrimaryChange << "ALTER TABLE " + table + " DROP PRIMARY KEY";
        else if (mysql(k) || k == K::OceanBaseOracle || k==K::DatabricksSql)
            statements << "ALTER TABLE " + table + " DROP PRIMARY KEY"+(k==K::DatabricksSql ? " RESTRICT" : "");
        else {if(before.primaryKeyName.isEmpty())fail("请重新读取主键约束名称");statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(before.primaryKeyName,k)+(k==K::Snowflake ? " RESTRICT" : "");}
    }
    for(auto old:before.columns) {
        auto now=std::find_if(after.columns.begin(),after.columns.end(),[&](auto a){return a.originalName==old.name;});
        if(now==after.columns.end()) {
            if (usesHiveFieldDdl(k) && hiveRemoved.contains(old.name)) continue;
            if(!old.protectedReason.isEmpty())fail(old.protectedReason);
            const auto drop = "ALTER TABLE " + table + (k == K::Firebird ? " DROP " : " DROP COLUMN ") +
                tableDdlIdentifier(old.name, k)+(k==K::Snowflake ? " RESTRICT" : "");
            if (oceanBaseReplaceKey && old.primaryKey) afterPrimaryChange << drop;
            else statements << drop;
            continue;
        }
        auto properties = *now;
        properties.primaryKey = old.primaryKey;
        const bool renamed = now->name != old.name;
        const bool changed = !sameProperties(old, properties);
        if(!renamed && !changed)continue;
        auto withoutComment=properties;withoutComment.comment=old.comment;
        if((usesJdbcCatalog(k) || usesVerifiedJdbcBaseTables(k)) && !hasJdbcTableObjects(k) && old.comment!=now->comment)fail("请通过 SQL 修改字段注释");
        if(!renamed && sameProperties(old,withoutComment) && !mysql(k) && k!=K::Snowflake && k!=K::DatabricksSql && !usesHiveFieldDdl(k))continue;
        if(!old.protectedReason.isEmpty())fail(old.protectedReason);
        auto column=tableDdlIdentifier(now->name,k);
        if(mysql(k)) {
            auto c=*now;c.attributes=old.attributes;
            statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+tableDdlIdentifier(old.name,k)+" "+columnSql(c,k);continue;
        }
        if (usesTranswarpWarehouse(k)) {
            const auto field=tableDdlIdentifier(old.name,k);
            const auto buckets=before.node.tableProperties.value("hiveBucketColumns").toStringList();
            if ((renamed || old.type!=now->type) && buckets.contains(old.name,Qt::CaseInsensitive))
                fail("Inceptor 分桶键的名称和类型需在存储迁移中调整。");
            if (old.type.compare(now->type,Qt::CaseInsensitive)!=0 &&
                !QStringList{"TEXTFILE","CSV","SEQUENCEFILE","RCFILE"}.contains(before.engine)) {
                static const QRegularExpression sized(R"(^\s*(CHAR|VARCHAR|DECIMAL)\s*\(\s*(\d+)\s*(?:,\s*(\d+)\s*)?\)\s*$)",
                    QRegularExpression::CaseInsensitiveOption);
                const auto a=sized.match(old.type),b=sized.match(now->type);
                const auto oldScale=a.captured(3).toInt(),newScale=b.captured(3).toInt();
                if (!a.hasMatch() || !b.hasMatch() || a.captured(1).compare(b.captured(1),Qt::CaseInsensitive)!=0 ||
                    newScale<oldScale || b.captured(2).toInt()-newScale < a.captured(2).toInt()-oldScale)
                    fail("该 Inceptor 存储格式仅允许扩大同类字段的长度或精度。");
            }
            if (old.nullable!=now->nullable && now->nullable) {
                const auto constraint=before.node.tableProperties.value("hiveNotNullConstraints").toMap().value(old.name).toString();
                if (constraint.isEmpty()) fail("Inceptor 未返回非空约束名，请重新读取。");
                statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(constraint,k);
            }
            if (!old.defaultExpression.isEmpty() && now->defaultExpression.isEmpty()) {
                if (old.defaultConstraint.isEmpty()) fail("Inceptor 未返回默认值约束名，请重新读取。");
                statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(old.defaultConstraint,k);
            }
            if (renamed || old.type!=now->type || old.comment!=now->comment ||
                (!now->nullable && old.nullable) || (!now->defaultExpression.isEmpty() && old.defaultExpression!=now->defaultExpression))
                statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+field+" "+columnSql(*now,k,false);
            continue;
        }
        if (k==K::Hive) {
            const auto prefix="ALTER TABLE "+table+" CHANGE COLUMN "+tableDdlIdentifier(old.name,k)+" "+column+" "+now->type;
            if (old.autoIncrement!=now->autoIncrement || old.generatedExpression!=now->generatedExpression ||
                old.collation!=now->collation || old.attributes!=now->attributes)
                fail("Hive 此字段属性需要通过原生 SQL 修改。");
            if (!before.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty() &&
                (renamed || old.type!=now->type))
                fail("Hive 分区表的字段变更需要明确分区迁移策略。");
            if (renamed || old.type!=now->type || old.comment!=now->comment)
                statements<<prefix+" COMMENT "+hiveSqlLiteral(now->comment)+" RESTRICT";
            const auto currentPrefix="ALTER TABLE "+table+" CHANGE COLUMN "+column+" "+column+" "+now->type;
            if (old.nullable!=now->nullable) {
                const auto constraint=before.node.tableProperties.value("hiveNotNullConstraints").toMap().value(old.name).toString();
                if (now->nullable) {
                    if (constraint.isEmpty()) fail("Hive 未返回非空约束名，请重新读取。");
                    statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(constraint,k);
                } else statements<<currentPrefix+" NOT NULL ENABLE";
            }
            if (old.defaultExpression!=now->defaultExpression) {
                if (!old.defaultConstraint.isEmpty())
                    statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(old.defaultConstraint,k);
                if (!now->defaultExpression.isEmpty()) statements<<currentPrefix+" DEFAULT "+now->defaultExpression+" ENABLE";
            }
            continue;
        }
        if(renamed) {
            if(k==K::SQLServer)statements<<"EXEC sys.sp_rename @objname="+literal(table+"."+tableDdlIdentifier(old.name,k),k)+", @newname="+literal(now->name,k)+", @objtype=N'COLUMN'";
            else if(k==K::Derby)statements<<"RENAME COLUMN "+table+"."+tableDdlIdentifier(old.name,k)+" TO "+column;
            else if(k==K::Firebird || k==K::HsqlDb)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+tableDdlIdentifier(old.name,k)+
                (k==K::HsqlDb ? " RENAME TO " : " TO ")+column;
            else statements<<"ALTER TABLE "+table+" RENAME COLUMN "+tableDdlIdentifier(old.name,k)+" TO "+column;
        }
        if(!changed)continue;
        if(k==K::SQLite)fail("当前 SQLite 支持增删字段及重命名；修改字段类型、默认值或约束需通过 SQL 重建表");

        if(now->primaryKey && now->nullable)fail("主键字段不能允许 NULL");
        if (k==K::DuckDb || k==K::Firebird) {
            if(k==K::Firebird && (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation))
                fail("请通过 SQL 修改 Firebird 已有字段的自增方式");
            if(old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("请通过 SQL 修改已有字段的生成表达式或排序规则");
            const auto prefix = "ALTER TABLE " + table + " ALTER COLUMN " + column;
            if(old.type!=now->type)statements<<prefix+" TYPE "+now->type;
            if(old.defaultExpression!=now->defaultExpression)
                statements<<prefix+(now->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+now->defaultExpression);
            if(old.nullable!=now->nullable)statements<<prefix+(now->nullable?" DROP NOT NULL":" SET NOT NULL");
        } else if(usesNativePostgres(k) || k==K::KwDb) {
            if(old.autoIncrement!=now->autoIncrement)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->autoIncrement?" ADD GENERATED "+QString(now->generation=="ALWAYS"?"ALWAYS":"BY DEFAULT")+" AS IDENTITY":" DROP IDENTITY");
            else if(old.autoIncrement && old.generation!=now->generation)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" SET GENERATED "+QString(now->generation=="ALWAYS"?"ALWAYS":"BY DEFAULT");
            if(old.type!=now->type)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" TYPE "+now->type;
            if(old.defaultExpression!=now->defaultExpression)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+now->defaultExpression);
            if(old.nullable!=now->nullable)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->nullable?" DROP NOT NULL":" SET NOT NULL");
        } else if(k==K::DatabricksSql) {
            if (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("请使用原生 SQL 修改标识、生成表达式或字段排序规则。");
            const auto prefix="ALTER TABLE "+table+" ALTER COLUMN "+column;
            if (old.type!=now->type) statements<<prefix+" TYPE "+now->type;
            if (old.defaultExpression!=now->defaultExpression)
                statements<<prefix+(now->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+now->defaultExpression);
            if (old.nullable!=now->nullable) statements<<prefix+(now->nullable?" DROP NOT NULL":" SET NOT NULL");
            if (old.comment!=now->comment) statements<<prefix+" COMMENT "+databricksLiteral(now->comment);
        } else if(k==K::Snowflake) {
            if (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("标识、虚拟表达式或排序规则的修改请使用原生 SQL。");
            const auto prefix="ALTER TABLE "+table+" ALTER COLUMN "+column;
            if (old.type!=now->type) statements<<prefix+" SET DATA TYPE "+now->type;
            if (old.defaultExpression!=now->defaultExpression) {
                if (!now->defaultExpression.isEmpty())
                    fail("已有字段的默认值只能移除。序列默认值变更请使用原生 SQL。");
                statements<<prefix+" DROP DEFAULT";
            }
            if (old.nullable!=now->nullable) statements<<prefix+(now->nullable ? " DROP NOT NULL" : " SET NOT NULL");
            if (old.comment!=now->comment)
                statements<<"COMMENT ON COLUMN "+table+"."+column+" IS "+snowflakeLiteral(now->comment);
        } else if (k==K::Redshift) {
            if (old.type!=now->type || old.nullable!=now->nullable || old.defaultExpression!=now->defaultExpression ||
                old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("Redshift 的类型、默认值、空值或标识属性变更请使用原生 SQL。");
        } else if(usesJdbcCatalog(k) || usesVerifiedJdbcBaseTables(k)) {
            if (k==K::Derby && (old.generatedExpression!=now->generatedExpression || old.collation!=now->collation || old.comment!=now->comment))
                fail("Derby 字段编辑只接受引擎支持的类型、默认值和空值修改。");
            if ((usesPostgresTableDesignJdbc(k) || k==K::Db2) &&
                (old.generatedExpression!=now->generatedExpression || old.collation!=now->collation))
                fail("请通过 SQL 修改已有字段的生成表达式或排序规则");
            if(old.autoIncrement!=now->autoIncrement || old.generation!=now->generation)
                fail("请通过 SQL 修改生成字段");
            if (old.type!=now->type && (k==K::Oscar || k==K::XuguDb))
                statements<<"ALTER TABLE "+table+" MODIFY "+column+" "+now->type;
            else if(old.type!=now->type)
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+
                    (usesPostgresCompatibleSql(k) ? " TYPE " : " SET DATA TYPE ")+now->type;
            if(old.defaultExpression!=now->defaultExpression)
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+
                    (now->defaultExpression.isEmpty() ? " DROP DEFAULT" :
                        (k==K::XuguDb ? " DEFAULT " : " SET DEFAULT ")+now->defaultExpression);
            if(old.nullable!=now->nullable)
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->nullable ? " DROP NOT NULL" : " SET NOT NULL");
        } else if(usesOracleSql(k) || usesSchemaOnlyJdbc(k)) {
            if((k==K::OceanBaseOracle || k==K::YashanDb) && (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                                        old.generatedExpression!=now->generatedExpression || old.collation!=now->collation))
                fail("请通过 SQL 修改已有字段的标识、生成表达式或排序规则");
            if(k==K::Dameng && old.autoIncrement!=now->autoIncrement)
                fail("请通过 SQL 修改达梦已有字段的自增方式");
            QStringList changes;
            if(old.type!=now->type)changes<<now->type;
            const bool removeDefault = k==K::Dameng && !old.defaultExpression.isEmpty() && now->defaultExpression.isEmpty();
            if(removeDefault)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" DROP DEFAULT";
            else if(old.defaultExpression!=now->defaultExpression)changes<<"DEFAULT "+(now->defaultExpression.isEmpty()?QString("NULL"):now->defaultExpression);
            if (old.nullable != now->nullable) {
                if (oceanBaseReplaceKey && old.primaryKey && !now->primaryKey && now->nullable)
                    afterPrimaryChange << "ALTER TABLE " + table + " MODIFY (" + column + " NULL)";
                else changes << (now->nullable ? "NULL" : "NOT NULL");
            }
            if(!changes.isEmpty())
                statements<<"ALTER TABLE "+table+" MODIFY ("+column+" "+changes.join(' ')+")";
        } else if(k==K::SQLServer) {
            if(old.defaultExpression!=now->defaultExpression){
                if(!old.defaultConstraint.isEmpty())statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(old.defaultConstraint,k);
                if(!now->defaultExpression.isEmpty())statements<<"ALTER TABLE "+table+" ADD DEFAULT "+now->defaultExpression+" FOR "+column;
            }
            statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" "+now->type+" "+old.attributes+(now->nullable?" NULL":" NOT NULL");
        }
    }
    for(auto c:after.columns)if(c.originalName.isEmpty()) {

        if (usesTranswarpWarehouse(k)) {
            statements<<"ALTER TABLE "+table+" ADD COLUMNS ("+columnSql(c,k,false)+")";
        } else if (k==K::Hive) {
            statements<<"ALTER TABLE "+table+" ADD COLUMNS ("+tableDdlIdentifier(c.name,k)+" "+c.type+
                (c.comment.isEmpty() ? QString{} : " COMMENT "+hiveSqlLiteral(c.comment))+") RESTRICT";
            const auto field=tableDdlIdentifier(c.name,k);
            const auto prefix="ALTER TABLE "+table+" CHANGE COLUMN "+field+" "+field+" "+c.type;
            if (!c.defaultExpression.isEmpty()) statements<<prefix+" DEFAULT "+c.defaultExpression+" ENABLE";
            if (!c.nullable) statements<<prefix+" NOT NULL ENABLE";
        } else if (k==K::DatabricksSql) {
            auto added=c;
            added.defaultExpression.clear();
            statements<<"ALTER TABLE "+table+" ADD COLUMNS ("+columnSql(added,k,false)+")";
            if (!c.defaultExpression.isEmpty())
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+tableDdlIdentifier(c.name,k)+" SET DEFAULT "+c.defaultExpression;
        }
        else statements<<"ALTER TABLE "+table+(usesOracleSql(k)?" ADD (":" ADD ")+columnSql(c,k,false)+(usesOracleSql(k)?")":"");
    }
    if (cockroachImplicitKey) {
        const auto keyName=tableDdlIdentifier(before.primaryKeyName,k);
        const auto fieldName="quesail_rowid_" + QString::fromLatin1(QCryptographicHash::hash(
            (before.node.schema + '/' + before.node.object + '/' + before.primaryKeyName).toUtf8(),
            QCryptographicHash::Sha256).toHex().left(14));
        const auto field=tableDdlIdentifier(fieldName,k);
        statements << "ALTER TABLE " + table + " ADD COLUMN " + field +
            " INT8 NOT VISIBLE NOT NULL DEFAULT unique_rowid(), DROP CONSTRAINT " + keyName +
            ", ADD CONSTRAINT " + keyName + " PRIMARY KEY (" + field + ")";
    }
    if (keyChanged && !requestedPrimary.isEmpty()) {
        auto keys = requestedPrimary;
        for (auto& key : keys) key = tableDdlIdentifier(key, k);
        if (k==K::CockroachDb || k==K::KwDb) {
            const auto action=existingPrimary.isEmpty() ? " ADD CONSTRAINT " +
                tableDdlIdentifier(before.primaryKeyName.isEmpty() ? "primary" : before.primaryKeyName,k) + " PRIMARY KEY ("
                : QString(" ALTER PRIMARY KEY USING COLUMNS (");
            statements<<"ALTER TABLE "+table+action+keys.join(", ")+")";
        }
        else if (oceanBaseReplaceKey)
            statements << "ALTER TABLE " + table + " MODIFY PRIMARY KEY (" + keys.join(", ") + ")";
        else {
            const auto keyName = k==K::TiDB || (k==K::Dameng && design::damengSystemConstraintName(before.primaryKeyName)) ?
                QString{} : before.primaryKeyName;
            auto& targetStatements = tiDbReplacePrimary ? afterPrimaryChange : statements;
            targetStatements<<"ALTER TABLE "+table+" ADD "+(keyName.isEmpty()?QString{}:"CONSTRAINT "+tableDdlIdentifier(keyName,k)+" ")+
                (k==K::Dameng?"NOT CLUSTER ":"")+"PRIMARY KEY ("+keys.join(", ")+")" +
                (k==K::TiDB?" NONCLUSTERED":usesHiveFieldDdl(k)?" DISABLE NOVALIDATE":"");
        }
    }
    if (usesHiveFieldDdl(k) && design::existingColumnOrder(before,after)!=design::columnOrder(after)) {
        auto current=design::existingColumnOrder(before,after);
        const auto desired=design::columnOrder(after);
        if (!before.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty())
            fail("Hive 分区表调整字段顺序需通过原生迁移 SQL。");
        for (int i=0;i<desired.size();++i) {
            const auto position=current.indexOf(desired[i]);
            if (position==i) continue;
            const auto field=tableDdlIdentifier(desired[i],k);
            statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+field+" "+field+" "+after.columns[i].type+
                (i ? " AFTER "+tableDdlIdentifier(desired[i-1],k) : " FIRST")+(k==K::Hive?" RESTRICT":"");
            current.move(position,i);
        }
    }
    if (k==K::DatabricksSql) {
        auto current=design::existingColumnOrder(before,after);
        const auto desired=design::columnOrder(after);
        for (int i=0;i<desired.size();++i) {
            const auto position=current.indexOf(desired[i]);
            if (position==i) continue;
            statements<<"ALTER TABLE "+table+" ALTER COLUMN "+tableDdlIdentifier(desired[i],k)+
                (i ? " AFTER "+tableDdlIdentifier(desired[i-1],k) : " FIRST");
            current.move(position,i);
        }
    }
    if(mysql(k)){
        auto current=design::existingColumnOrder(before,after);auto desired=design::columnOrder(after);
        for(int i=0;i<desired.size();++i){int at=current.indexOf(desired[i]);if(at==i)continue;const auto& c=after.columns[i];if(!c.protectedReason.isEmpty())fail(c.protectedReason);statements<<"ALTER TABLE "+table+" MODIFY COLUMN "+columnSql(c,k)+(i==0?" FIRST":" AFTER "+tableDdlIdentifier(desired[i-1],k));current.move(at,i);}
    }
    for (const auto &index : tiDbPrimaryGuards)
        afterPrimaryChange << "DROP INDEX " + index + " ON " + table;
    statements << afterPrimaryChange << tableObjectCreates(p,before,after) << tablePropertySql(p,before,after);
    if(mysql(k)){
        QStringList combined,remaining;int anchor=-1;auto prefix="ALTER TABLE "+table+" ";auto suffix=" ON "+table;
        const QRegularExpression createIndex("^CREATE (?:UNIQUE |FULLTEXT |SPATIAL )?INDEX ");
        for(const auto& statement:statements){
            const bool indexCreate = createIndex.match(statement).hasMatch() && statement.contains(" ON "+table+" ");
            const bool indexDrop = statement.startsWith("DROP INDEX ") && statement.endsWith(suffix);
            // TiDB validates a multi-action ALTER against the pre-change schema.
            if ((k == K::OceanBase && statement.startsWith(prefix+"TABLESPACE ")) ||
                ((k == K::PolarDbMySql || k == K::PolarDbXStandard || k == K::GreatSql) && statement.startsWith(prefix+"TABLESPACE="))) {
                remaining << statement;
                continue;
            }
            if (k == K::TiDB && (indexCreate || indexDrop || statement.startsWith(prefix+"RENAME INDEX ") ||
                                 statement.startsWith(prefix+"DROP CONSTRAINT ") ||
                                 statement.startsWith(prefix+"ALTER CONSTRAINT ") ||
                                 (tiDbReplacePrimary && (statement.startsWith(prefix+"DROP PRIMARY KEY") ||
                                                         statement.startsWith(prefix+"ADD PRIMARY KEY"))))) {
                remaining << statement;
                continue;
            }
            QString clause;if(statement.startsWith(prefix) && !statement.mid(prefix.size()).startsWith("DROP FOREIGN KEY ") && !statement.mid(prefix.size()).startsWith("DROP CHECK ") && !statement.mid(prefix.size()).startsWith("ADD CONSTRAINT "))clause=statement.mid(prefix.size());else if(indexDrop)clause="DROP INDEX "+statement.mid(11,statement.size()-11-suffix.size());
            else if(indexCreate){auto pos=statement.indexOf(" ON "+table+" ");clause="ADD "+statement.mid(7,pos-7)+statement.mid(pos+4+table.size());}
            if(clause.isEmpty())remaining<<statement;else{if(anchor<0)anchor=remaining.size();combined<<clause;}
        }
        if(!combined.isEmpty())remaining.insert(qMax(0,anchor),prefix+combined.join(",\n    "));return remaining;
    }
    // XuguDB DDL commits separately from JDBC DML. Reject multi-statement
    // saves so one failure cannot leave the table half migrated.
    if (k==K::XuguDb && statements.size()>1)
        fail("虚谷的表结构保存每次提交一条 DDL，请分次保存这些修改。");
    return statements;
}
TableDesignResult applyTableChanges(const ConnectionProfile& p,const TableDefinition& original,
                                    const TableDefinition& requested,const Cancellation& cancel) {
    if (isGenericJdbc(p.driver)) return applyGenericJdbcTableChanges(p,original,requested,cancel);
    auto before=original, after=requested;
    if (p.driver==K::ManticoreSearch && !before.exists) after.node.object=after.node.name=manticoreCreatedName(after.node.object);
    TableDesignResult result;result.definition=before;bool transaction=false,commitAttempted=false;std::unique_ptr<Database> db;
    QString gbaseRecoverKey;
    bool gbaseKeyDropped=false;
    const bool driverTransaction = isInterSystems(p.driver) || p.driver==K::Derby || (usesVerifiedJdbcBaseTables(p.driver) && p.driver!=K::XuguDb) || usesInformixObjectCatalog(p.driver) || p.driver==K::Firebird || p.driver==K::Db2 ||
                                   usesPostgresTableDesignJdbc(p.driver) || hasGaussDatabaseNode(p.driver);
    auto transact = [&](TransactionAction action, const Cancellation& token) {
        if (hasGaussDatabaseNode(p.driver)) {
            gaussTransaction(*db,action,token);
        } else if (driverTransaction) {
            const auto response=db->transaction(action,token);
            if (response.cancelled) fail("操作已停止");
            if (!response.error.isEmpty()) fail(response.error);
        } else {
            const auto command = action==TransactionAction::Commit ? "COMMIT" :
                action==TransactionAction::Rollback ? "ROLLBACK" :
                p.driver==K::SQLServer ? "BEGIN TRANSACTION" : p.driver==K::SQLite ? "BEGIN IMMEDIATE" : "BEGIN";
            checked(*db,command,token);
        }
    };
    try {
        if(p.http.enabled)fail("HTTP 隧道不支持表设计会话，请使用直连或 SSH 保存结构");
        if(p.readOnly)fail("只读连接无法保存表结构");
        if(cancel->load()) {result.cancelled=true;return result;}
        if (isInterSystems(p.driver) || isStreamingSql(p.driver)) {
            auto connection=scopeDatabase(p,after.node);
            connection.advanced.initialSql.clear();
            db=connectDatabase(connection);
            if (before.exists) {
                const auto live=readTableDefinition(*db,connection,before.node,cancel,true);
                if ((isInterSystems(p.driver) && (live.node.key!=before.node.key ||
                     !live.node.tableProperties.value("interSystemsDdlAllowed").toBool())) ||
                    live.rawSql!=before.rawSql || live.objects!=before.objects || live.comment!=before.comment ||
                    live.columns!=before.columns) fail("表结构已变化，请重新加载。");
            }
        }
        if (p.driver==K::Ignite3 || p.driver==K::Ignite2) {
            auto connection=p;
            connection.advanced.initialSql.clear();
            db=connectDatabase(connection);
            applyQuerySchema(*db,p,after.node.schema,cancel);
        }
        if (p.driver==K::DuckDb) {
            db=connectDatabase(p);
            const auto catalog=checked(*db,"SELECT current_database()",cancel).rows.value(0).value(0).toString();
            if(catalog.isEmpty())fail("无法读取 DuckDB Catalog");
            for (auto* node : {&before.node, &after.node}) {
                if (!node->database.isEmpty() && node->database!=p.database && node->database!=catalog)
                    fail("DuckDB 表设计请在当前连接的 Catalog 中操作");
                node->database=catalog;
            }
        }
        if ((p.driver == K::Dolt || p.driver==K::Doltgres || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql ||
             hasGaussDatabaseNode(p.driver) || p.driver==K::Snowflake || p.driver==K::DatabricksSql || p.driver==K::HsqlDb || p.driver==K::Derby || usesHiveFieldDdl(p.driver) || usesSparkObjectDialect(p.driver) || p.driver==K::Impala) && isSystemCatalogNode(p.driver,after.node))
            fail("系统表仅供查看。");
        if (p.driver == K::TimescaleDb) {
            if (isSystemCatalogNode(p.driver,after.node)) fail("系统分块和目录仅供查看。");
            auto scoped=p;
            if (!after.node.database.isEmpty()) scoped.database=after.node.database;
            scoped.advanced.initialSql.clear();
            db=connectDatabase(scoped);
            if (!before.exists && after.node.tableProperties.value("timescaleHypertableDraft").toBool())
                after.node.tableProperties["timescaleExtensionSchema"]=timescaleExtensionSchema(*db,cancel);
        }
        if (p.driver==K::KwDb) {
            if (isSystemCatalogNode(p.driver,after.node)) fail("KWDB 系统对象仅供查看。");
            auto scoped = p;
            if (!after.node.database.isEmpty()) scoped.database = after.node.database;
            if (scoped.database.isEmpty()) fail("请选择 KWDB 数据库。");
            scoped.advanced.initialSql.clear();
            db = connectDatabase(scoped);
            after.node.database = scoped.database;
            const auto mode = kwdbDatabaseMode(*db,scoped.database,cancel);
            if (before.exists && before.node.tableProperties.value("kwdbEngine")!=mode)
                fail("KWDB 数据库模式发生变化，请重新加载。");
            after.node.tableProperties["kwdbEngine"] = mode;
            if (before.exists) {
                const auto current=readKwDbTable(*db,scoped,before.node,cancel,true);
                if (current.node.key!=before.node.key || current.rawSql!=before.rawSql)
                    fail("KWDB 结构已变化，请重新加载。");
            }
        }
        auto statements=tableChangeSql(p,before,after);if(statements.isEmpty()){result.definition=after;return result;}
        if(cancel->load()) {result.cancelled=true;return result;}
        if (!db) {
            auto connection = usesInformixObjectCatalog(p.driver) ? informixObjectProfile(p,after.node) : p;
            if (p.driver==K::Dremio) connection.advanced.initialSql.clear();
            if (isTrinoFamily(p.driver) || p.driver==K::GBase8a) {
                connection.database=after.node.database;
                connection.advanced.initialSql.clear();
            }
            if (p.driver==K::Impala) {
                if (!after.node.database.isEmpty()) connection.database=after.node.database;
                connection.advanced.initialSql.clear();
            }
            if (usesSparkObjectDialect(p.driver)) {
                connection=scopeSparkCatalog(std::move(connection),after.node.database);
                connection.advanced.initialSql.clear();
            }
            if (p.driver==K::Snowflake || p.driver==K::DatabricksSql || usesHiveFieldDdl(p.driver)) {
                connection.database=usesHiveFieldDdl(p.driver) ? after.node.schema : after.node.database;
                connection.advanced.initialSql.clear();
            }
            if (p.driver == K::OceanBase || p.driver == K::PolarDbMySql || p.driver == K::PolarDbX ||
            p.driver == K::PolarDbXStandard || p.driver == K::GreatSql)
                connection.advanced.initialSql.clear();
            if (p.driver == K::Dolt || p.driver==K::Doltgres || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql ||
                (p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver) ||
                 hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver))) {
                connection.database=scopeDatabase(p,after.node).database;
                connection.advanced.initialSql.clear();
            }
            db = connectDatabase(connection);
            if (p.driver==K::BigQuery) db->setQuerySchema(after.node.schema,cancel);
            if (p.driver==K::Inceptor && !before.exists && after.engine=="TORC")
                checked(*db,"SET transaction.type=inceptor",cancel);
            if (p.driver == K::Dolt) prepareDoltWrite(*db,connection.database,cancel);
            if (p.driver==K::Doltgres) prepareDoltgresWrite(*db,connection.database,cancel);
            if (hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver) || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) ||
                usesPostgresCoordinator(p.driver)) {
                after.node.database=requirePostgresJdbcDatabase(*db,after.node.database,cancel,p.driver);
                if (before.exists && before.node.database!=after.node.database)
                    fail("当前 JDBC 表设计需要原始数据库身份，请重新读取。");
            }
        }
        if (p.driver == K::OceanBase || p.driver == K::PolarDbMySql || p.driver == K::PolarDbXStandard || p.driver == K::GreatSql)
            checked(*db,"SET SESSION foreign_key_checks=1",cancel);
        if (p.driver == K::TiDB || p.driver == K::PolarDbMySql || p.driver == K::PolarDbX ||
            p.driver == K::PolarDbXStandard || p.driver == K::GreatSql || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql) {
            const auto addedOrChanged = [&](TableObjectKind kind) {
                return std::any_of(after.objects.cbegin(), after.objects.cend(), [&](const auto &object) {
                    return object.kind == kind && std::find(before.objects.cbegin(), before.objects.cend(), object) ==
                        before.objects.cend();
                });
            };
            const bool foreign = addedOrChanged(TableObjectKind::ForeignKey);
            const bool check = addedOrChanged(TableObjectKind::Check);
            if ((p.driver == K::GoldenDb || p.driver == K::CustomMySql) && check &&
                !readsEnforcedMySqlChecks(*db,cancel))
                fail("当前服务器未提供可验证的 CHECK 约束目录。");
            if (p.driver == K::GoldenDb && foreign &&
                !goldenDbCatalogAvailable(*db,"SELECT constraint_name FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE 1=0",cancel))
                fail("当前 GoldenDB 租户未提供外键约束目录。");
            if (p.driver == K::TdSql && check &&
                (QVersionNumber::fromString(db->serverVersion()) < QVersionNumber(8,0,16) ||
                 !readsEnforcedMySqlChecks(*db,cancel)))
                fail("需要提供 CHECK 约束目录的 TDSQL MySQL 8.0.16 或以上版本。");
            if ((p.driver == K::PolarDbMySql || p.driver == K::PolarDbX || p.driver == K::PolarDbXStandard || p.driver == K::GreatSql) && check &&
                !readsEnforcedMySqlChecks(*db,cancel))
                fail("当前 PolarDB 内核未提供会实际执行的 CHECK 约束。");
            if (p.driver == K::TiDB && (foreign || check)) {
                const auto version = compilerDistributedMySqlVersion(p.driver, DatabaseVersion::Auto,
                                                                    DatabaseVersion::Unknown, db->serverVersion());
                if (foreign && (!version || !version->couldMeet(6,6)))
                    fail("新增或修改有效外键需要 TiDB 6.6 或更高版本。");
                if (check && (!version || !version->couldMeet(7,2)))
                    fail("检查约束需要 TiDB 7.2 或更高版本。");
                if (foreign && !checked(*db,"SELECT UPPER(CAST(@@SESSION.foreign_key_checks AS CHAR)) IN ('ON','1')",cancel).rows.value(0).value(0).toBool())
                    fail("当前会话的 foreign_key_checks 已关闭，请先启用外键检查。");
                if (check && !checked(*db,"SELECT UPPER(CAST(@@GLOBAL.tidb_enable_check_constraint AS CHAR)) IN ('ON','1')",cancel).rows.value(0).value(0).toBool())
                    fail("当前集群的 tidb_enable_check_constraint 已关闭，请先启用检查约束。");
            }
        }
        if (isOceanBase(p.driver) && before.exists && primary(before) != primary(after, true)) {
            const auto version = db->serverVersion();
            const auto mysqlVersion = compilerDistributedMySqlVersion(
                p.driver, DatabaseVersion::Auto, DatabaseVersion::Unknown, version);
            if (p.driver == K::OceanBase ? !mysqlVersion || !mysqlVersion->couldMeet(4,0)
                                       : QVersionNumber::fromString(version).majorVersion() < 4)
                fail("在已有表上新增、替换或删除主键需要 OceanBase 4.0 或更高版本。");
        }
        if (p.driver==K::YugabyteDb && before.exists && !primary(before).isEmpty() &&
            !primary(after).isEmpty() && primary(before)!=primary(after,true)) {
            const auto supported=checked(*db,"SELECT current_setting('yb_enable_alter_table_rewrite',true)",cancel);
            if (supported.rows.value(0).value(0).toString()!="on")
                fail("替换现有主键需要启用 YugabyteDB 的原生表重写。可单独添加或删除显式主键。");
        }
        if (usesSchemaOnlyJdbc(p.driver) || p.driver == K::DuckDb || p.driver==K::XuguDb || p.driver==K::Derby)
            applyQuerySchema(*db, p, after.node.schema, cancel);
        if (usesInformixObjectCatalog(p.driver)) {
            if (!informixLoggedDatabase(*db,before.node.database,cancel))
                fail("Informix 结构变更需要启用日志的目标数据库。");
            checked(*db,"SET LOCK MODE TO WAIT 5",cancel);
        }
        const bool rebuild=p.driver==K::SQLite && before.exists && requiresSqliteRebuild(before,after);
        if(rebuild){checked(*db,"PRAGMA foreign_keys=OFF",cancel);checked(*db,"PRAGMA legacy_alter_table=ON",cancel);}
        if(p.driver==K::SQLite || (usesNativePostgres(p.driver) && !isDistributedPostgres(p.driver)) || p.driver==K::SQLServer ||
           p.driver==K::DuckDb || p.driver==K::OpenGauss || driverTransaction) {
            transact(TransactionAction::Begin,cancel);
            transaction=true;
            if (isInterSystems(p.driver)) {
                checked(*db,"SET OPTION LOCK_TIMEOUT = 5",cancel);
                checked(*db,"START TRANSACTION",cancel);
                if (before.exists)
                    checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE WAIT 5",cancel);
            }
            if (p.driver==K::IvorySql)
                checked(*db,"SET LOCAL ivorysql.identifier_case_switch = normal",cancel);
        }
        if(before.exists && ((usesNativePostgres(p.driver) && !isDistributedPostgres(p.driver) && p.driver!=K::Doltgres) ||
                             usesGaussJdbc(p.driver) || usesPostgresTableDesignJdbc(p.driver))) {
            const bool gauss = usesGaussCatalog(p.driver) || usesPostgresTableDesignJdbc(p.driver);
            if (!gauss) checked(*db,"SET LOCAL lock_timeout=5000",cancel);
            checked(*db,"LOCK TABLE "+tableDdlName(p,before.node)+" IN ACCESS EXCLUSIVE MODE"+
                        (gauss ? " NOWAIT" : ""),cancel);
        }
        if (usesInformixObjectCatalog(p.driver))
            checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE",cancel);
        if (usesVerifiedJdbcBaseTables(p.driver) && before.exists) {
            if (before.node.key.isEmpty() || isSystemCatalogNode(p.driver,before.node))
                fail("请选择身份已确认的用户表。");
            if (p.driver!=K::XuguDb)
                checked(*db,verifiedJdbcWriteLockSql(p.driver,tableQualifiedName(p,before.node),true),cancel);
        }
        if (p.driver==K::Derby && before.exists)
            checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE",cancel);
        if (p.driver==K::Db2) {
            checked(*db,"SET CURRENT LOCK TIMEOUT 5",cancel);
            if (before.exists)
                checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE",cancel);
        }
        if (p.driver==K::Dremio && before.exists && !dremioIcebergTable(*db,before.node,cancel))
            fail("表结构编辑需要 Iceberg 表。");
        if (before.exists) {
            if (!before.detailsLoaded) fail("请重新读取完整表结构后再保存。");
            const auto current=readTableDefinition(*db,p,before.node,cancel);
            if (p.driver==K::OceanBase && current.node.tableProperties.contains("oceanbaseContainerView"))
                fail("此表是物化视图的内部容器。请在对应的普通基表上修改字段或约束。");
            if (isInterSystems(p.driver) && (current.node.key!=before.node.key ||
                !current.node.tableProperties.value("interSystemsDdlAllowed").toBool()))
                fail("InterSystems 表身份或 DDL 权限已变化，请重新读取。");
            if (p.driver==K::Ignite3 &&
                current.node.tableProperties.value("ignite3IndexIds")!=before.node.tableProperties.value("ignite3IndexIds"))
                fail("Ignite 3 索引身份已变化，请重新读取。");
            if ((isTrinoFamily(p.driver) || p.driver==K::Dremio) && current.rawSql!=before.rawSql)
                fail("原生表定义已变化，请重新读取。");
            if ((usesVerifiedJdbcBaseTables(p.driver) || p.driver==K::Derby) && current.node.key!=before.node.key)
                fail("表身份已变化，请重新读取。");
            if (usesInformixObjectCatalog(p.driver) && current.node.key!=before.node.key)
                fail("Informix 表身份或版本已变化，请重新读取。");
            if (((p.driver==K::ClickHouse || p.driver==K::Databend || p.driver==K::Teradata || p.driver==K::GBase8a) && current.node.key!=before.node.key) ||
                (p.driver==K::Phoenix && current.node.tableProperties.value("phoenixSequence")!=before.node.tableProperties.value("phoenixSequence")) ||
                !sameTableStructure(current,before))
                fail("表结构已被其他操作修改，请重新读取后再保存。");
        }
        if (p.driver==K::GBase8a) {
            const auto selected=checked(*db,"SELECT DATABASE()",cancel);
            if (selected.rows.value(0).value(0).toString()!=after.node.database)
                fail("GBase 8a 会话未打开目标数据库。");
            setGbaseBackslashEscaping(*db,cancel);
            const auto target="ALTER TABLE "+tableQualifiedName(p,after.node);
            const auto drop=target+" DROP PRIMARY KEY";
            const auto add=target+" ADD PRIMARY KEY ";
            const bool adding=std::any_of(statements.cbegin(),statements.cend(),[&](const auto& ddl){return ddl.startsWith(add);});
            if (adding) {
                const auto setting=checked(*db,"SHOW VARIABLES LIKE 'gbase_primary_key_enable'",cancel);
                const auto& value=setting.rows.value(0);
                if (setting.rows.size()!=1 || value.value(0).toString().compare("gbase_primary_key_enable",Qt::CaseInsensitive)!=0 ||
                    !QStringList{"1","ON","TRUE"}.contains(value.value(1).toString().toUpper()))
                    fail("新增 GBase 8a 主键需要服务器启用 gbase_primary_key_enable。");
                if (statements.contains(drop) && before.node.tableProperties.value("gbaseEnforcedPrimaryKey").toBool()) {
                    if (statements.size()!=2 || statements.front()!=drop)
                        fail("请单独保存 GBase 8a 主键替换，以便失败时恢复原主键。");
                    QStringList fields;
                    for (const auto i:primaryKeyColumns(before)) fields<<before.columns[i].name;
                    gbaseRecoverKey=add+"("+formatIdentifierList(fields,p.driver)+")";
                }
            }
        }
        if (isMySqlFamily(p.driver))
            validateMySqlForeignKeys(*db, p, before, after, cancel);
        QString mysqlMode;
        if(mysql(p.driver)){auto mode=checked(*db,"SELECT @@SESSION.sql_mode",cancel);mysqlMode=mode.rows.isEmpty()?QString{}:mode.rows[0][0].toString();}
        for(auto sql:statements) {if(cancel->load())fail("保存已停止");
            if(mysql(p.driver)){auto mode=mysqlMode;bool originalTrigger=false;for(const auto& object:after.objects)if(object.kind==TableObjectKind::Trigger && object.sql==sql && !object.sqlMode.isEmpty()){mode=object.sqlMode;originalTrigger=true;break;}if(!originalTrigger && !mode.split(',').contains("NO_BACKSLASH_ESCAPES"))mode+=(mode.isEmpty()?QString{}:",")+"NO_BACKSLASH_ESCAPES";checked(*db,"SET SESSION sql_mode="+literal(mode,p.driver),cancel);}
            const auto asyncColumn=isOlapColumnChange(p,after.node,sql);
            QString priorJob,priorDefinition;
            if (asyncColumn) {
                priorJob=latestOlapColumnJob(*db,p,after.node,cancel);
                priorDefinition=checked(*db,"SHOW CREATE TABLE "+olapName(p,after.node),cancel).rows.value(0).value(1).toString();
                if (priorDefinition.isEmpty()) fail("未能确认当前表定义。");
            }
            executeTableDdl(*db,p,after.node,sql,cancel);
            ++result.appliedStatements;
            if (isInterSystems(p.driver)) {
                const auto level=checked(*db,"SELECT $TLEVEL",cancel).rows.value(0).value(0).toInt();
                if (level<1) {
                    transaction=false;
                    fail("服务器结束了结构变更事务，请重新读取以确认已保存的操作。");
                }
            }
            if (p.driver==K::Ignite3 && statements.size()==2 && result.appliedStatements==1) {
                const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[](const auto& index) {
                    return !index.originalName.isEmpty() && index.originalName!=index.name;
                });
                if (replacement==after.objects.cend()) fail("缺少 Ignite 3 索引替换身份。");
                const auto current=readIgnite3Table(*db,after.node,cancel,true);
                const auto indexes=current.node.tableProperties.value("ignite3IndexIds").toMap();
                const auto original=before.node.tableProperties.value("ignite3IndexIds").toMap();
                const auto available=std::any_of(current.objects.cbegin(),current.objects.cend(),[&](const auto& index) {
                    return index.name==replacement->name && index.enabled;
                });
                if (!available || !original.contains(replacement->originalName) ||
                    original.value(replacement->originalName)!=indexes.value(replacement->originalName))
                    fail("替代索引尚未验证或原索引身份已变化，已保留原索引。");
            }
            if (p.driver==K::Ignite2 && statements.size()==2 && result.appliedStatements==1) {
                const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[](const auto& index) {
                    return !index.originalName.isEmpty() && index.name!=index.originalName;
                });
                if (replacement==after.objects.cend()) fail("缺少 Ignite 2 替代索引。");
                const auto original=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& index) {
                    return index.name==replacement->originalName;
                });
                const auto current=readIgnite2Table(*db,after.node,cancel,true);
                const auto available=std::any_of(current.objects.cbegin(),current.objects.cend(),[&](const auto& index) {
                    return index.name==replacement->name && index.protectedReason.isEmpty();
                });
                if (!available || original==before.objects.cend() ||
                    std::find(current.objects.cbegin(),current.objects.cend(),*original)==current.objects.cend())
                    fail("Ignite 2 新索引无法确认或原索引定义已变化，已保留原索引。");
            }
            if (!gbaseRecoverKey.isEmpty() && sql.endsWith(" DROP PRIMARY KEY")) gbaseKeyDropped=true;
            if (asyncColumn) waitForOlapColumnChange(*db,p,after.node,priorJob,priorDefinition,cancel);
        }
        if ((p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver) ||
                 hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver)) &&
            after.tablespace!=before.tablespace && !after.tablespace.isEmpty()) {
            const PostgresCatalogNames names(p.driver);
            const auto target = p.driver==K::HighGo
                ? "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=" +
                    literal(after.node.schema,p.driver) + " AND c.relname=" + literal(after.node.object,p.driver)
                : "WHERE c.oid="+literal(p.driver==K::IvorySql ? ivorySqlCatalogRelationName(after.node) :
                    tableQualifiedName(p,after.node),p.driver)+"::regclass";
            const auto placement=checked(*db,"SELECT s.spcname FROM "+names.object("class")+" c "
                "JOIN "+names.object("database")+" d ON d.datname=current_database() "
                "JOIN "+names.object("tablespace")+" s ON s.oid=COALESCE(NULLIF(c.reltablespace,0),d.dattablespace) "
                +target,cancel);
            if (placement.rows.value(0).value(0).toString()!=after.tablespace)
                fail("服务器未采用指定表空间。已取消本次保存，请确认部署支持自定义表空间。");
        }
        if(mysql(p.driver))checked(*db,"SET SESSION sql_mode="+literal(mysqlMode,p.driver),cancel);
        if(rebuild && !checked(*db,"PRAGMA foreign_key_check",cancel).rows.isEmpty())fail("修改后存在外键不一致，已取消保存");
        if(transaction) {commitAttempted=true;transact(TransactionAction::Commit,cancel);transaction=false;}
        result.definition=after;result.definition.exists=true;
        // Acknowledged DDL and the refreshed catalog have separate outcomes.
        try {
            auto refreshed=readTableDefinition(*db,p,after.node,cancel);
            if (p.driver==K::Dremio && before.exists && primary(before)!=primary(after)) {
                if (!refreshed.node.tableProperties.value("dremioPrimaryKnown").toBool() ||
                    primary(refreshed)!=primary(after))
                    fail("Dremio 已接受主键变更，但目录尚未确认结果，请重新读取。");
            }
            result.definition=std::move(refreshed);
        } catch(const std::exception& e) {
            result.refreshError=QString::fromUtf8(e.what());
            result.definition.detailsLoaded=false;
            for(auto& c:result.definition.columns)c.originalName=c.name;
            for(auto& o:result.definition.objects)o.originalName=o.name;
        }
    } catch(const std::exception& e) {
        result.error=QString::fromUtf8(e.what());result.cancelled=cancel->load();
        if(transaction && db) {try {transact(TransactionAction::Rollback,cancellation());result.rolledBack=true;}catch(...) {db.reset();if(!commitAttempted)result.rolledBack=true;} }
        if (db && gbaseKeyDropped && result.appliedStatements==1) {
            try {
                const auto token=cancellation();
                const auto identity=gbaseWritableTableId(*db,before.node,token,false);
                if (identity.isEmpty() || (!before.node.key.isEmpty() && identity!=before.node.key))
                    fail("目标表身份已变化。");
                const auto fresh=readTableDefinition(*db,p,before.node,token);
                if (!primaryKeyColumns(fresh).isEmpty()) fail("表已存在新的主键。");
                checked(*db,gbaseRecoverKey,token);
                result.appliedStatements=0;
                result.error+="\n已恢复原全局 HASH 主键。";
            } catch (const std::exception& restore) {
                result.error+="\n原主键恢复失败："+QString::fromUtf8(restore.what());
            }
        }
        result.partial=result.appliedStatements>0 && !result.rolledBack;
        if (result.partial && !before.exists) {
            result.definition.node=after.node;
            result.definition.exists=true;
            result.definition.detailsLoaded=false;
        }
    }
    return result;
}
}
