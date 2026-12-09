#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "hsql_objects.hpp"
#include "derby_objects.hpp"
#include "ignite3_objects.hpp"
#include "ignite2_objects.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "table_design_internal.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/result_export.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/database_tools.hpp"
#include "jdbc_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "table_design_internal.hpp"
#include "quesail/view_design.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/sqlserver_dependency_drop.hpp"
#include "quesail/object_management.hpp"
#include "data_generation_internal.hpp"
#include "dolt_catalog.hpp"
#include <QUuid>
#include "quesail/tdsql_table.hpp"
#include "quesail/database.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/pgwire_export.hpp"
#include "quesail/cockroach_schema_export.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/oracle_schema_export.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/result_export.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include "quesail/sql.hpp"
#include <QFile>
#include <QSaveFile>
#include <QRegularExpression>
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
#include <QRegExp>
#endif
#include <QSet>
#include <QJsonArray>
#include <QJsonDocument>
#include <limits>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QFileInfo>
#include <QDir>
#include <QCryptographicHash>
#include <functional>
#include <algorithm>
#include <cmath>

namespace quesail {
namespace {
using K=DatabaseKind;using A=TableAction;
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
bool mysql(K k){return quesail::isMySqlFamily(k);}
bool copiesCatalogTable(K kind) { return kind == K::OceanBaseOracle || kind == K::Db2 || usesSchemaOnlyJdbc(kind); }
bool verifiesCopyIdentity(K kind) {
    return copiesCatalogTable(kind) || kind==K::OceanBase || kind==K::PolarDbMySql || kind==K::PolarDbX ||
        kind==K::PolarDbXStandard || kind==K::GreatSql || kind==K::Dolt || kind==K::TdSql ||
        kind==K::GoldenDb || kind==K::CustomMySql || kind==K::YugabyteDb || kind==K::Snowflake || kind==K::DatabricksSql || isSpanner(kind) || kind==K::SapHana;
}
bool usesTableTransaction(K kind) { return isInterSystems(kind) || kind==K::HsqlDb || kind==K::Derby || kind==K::Ignite3 || kind==K::Ignite2 || usesVerifiedJdbcBaseTables(kind) || usesInformixObjectCatalog(kind) || hasAnalyticalJdbcWorkbench(kind) || kind==K::Access || isSpanner(kind) || kind==K::SapHana || kind == K::Firebird || kind==K::Snowflake || kind==K::DatabricksSql ||
    usesPostgresJdbcBindings(kind) || copiesCatalogTable(kind); }
bool typedTableData(K kind) { return usesOracleSql(kind) || kind == K::Db2 || usesSchemaOnlyJdbc(kind); }
bool nativeCsv(K kind) { return kind == K::DuckDb || kind == K::Firebird; }
bool typedMySqlTableFiles(K kind) {
    return kind == K::CustomMySql || kind == K::TiDB || kind == K::OceanBase || kind == K::PolarDbMySql || kind == K::PolarDbX ||
           kind == K::PolarDbXStandard || kind == K::GreatSql || kind == K::Dolt || kind == K::TdSql || kind == K::GoldenDb;
}
bool csvBinaryField(const QString& type, K kind) {
    if (kind==K::Ignite3 || kind==K::Ignite2) return type.section('(',0,0).endsWith("BINARY",Qt::CaseInsensitive);
    if (typedMySqlTableFiles(kind) && type.section('(',0,0).compare("BIT",Qt::CaseInsensitive) == 0) return true;
    if (kind == K::SQLServer && (type.compare("geography", Qt::CaseInsensitive) == 0 || type.compare("hierarchyid", Qt::CaseInsensitive) == 0)) return true;
    if (kind==K::SapHana) return type.section('(',0,0).toUpper()=="VARBINARY" || type.section('(',0,0).toUpper()=="BINARY";
    if (isSpanner(kind)) return type.section('(',0,0).toUpper()==(kind==K::SpannerPostgres ? "BYTEA" : "BYTES");
    if (kind==K::Access) return QStringList{"OLE","BLOB","BINARY","VARBINARY","LONGVARBINARY"}.contains(type.section('(',0,0).toUpper());
    if (kind == K::DuckDb) return type.compare("BLOB", Qt::CaseInsensitive) == 0;
    if (kind == K::Firebird && type.startsWith("BLOB SUB_TYPE ", Qt::CaseInsensitive)) {
        const auto subtype = type.section(' ', -1).toInt();
        if (subtype != 0 && subtype != 1) fail("此 Firebird BLOB 子类型需要使用原生数据工具导入。");
        return subtype == 0;
    }
    static const QRegularExpression binary(
        "\\b(tinyblob|mediumblob|longblob|blob|bytea|binary|varbinary|raw|image|geometry|point|linestring|polygon|multipoint|multilinestring|multipolygon|geometrycollection)\\b",
        QRegularExpression::CaseInsensitiveOption);
    return binary.match(type).hasMatch();
}
void protectSourceFile(const ConnectionProfile& profile, const QString& path) {
    if (profile.driver != K::SQLite && !nativeCsv(profile.driver)) return;
    const auto source = QFileInfo(profile.database).canonicalFilePath();
    if (source.isEmpty()) return;
    const QFileInfo output(path);
    const QDir parent(output.absolutePath());
    const auto canonicalParent = parent.canonicalPath();
    const auto destination = output.exists() ? output.canonicalFilePath()
        : QDir(canonicalParent.isEmpty() ? parent.absolutePath() : canonicalParent).filePath(output.fileName());
    const QStringList reserved{source, source + "-wal", source + "-shm", source + "-journal", source + ".wal"};
    if (reserved.contains(destination)) fail("输出文件不能覆盖源数据库或其日志文件。");
}

QString literal(const QVariant& value,K k) {
    if(!value.isValid())return "NULL";
    if(value.userType()==QMetaType::Int || value.userType()==QMetaType::LongLong || value.userType()==QMetaType::UInt || value.userType()==QMetaType::ULongLong || value.userType()==QMetaType::Bool)return value.userType()==QMetaType::Bool?(value.toBool()?"1":"0"):value.toString();
    if(value.userType()==QMetaType::Double){if(!std::isfinite(value.toDouble()))fail("暂不支持导出非有限浮点值");return QString::number(value.toDouble(),'g',17);}
    const auto bytes=value.userType()==QMetaType::QByteArray?value.toByteArray():value.toString().toUtf8();
    const bool binary=value.userType()==QMetaType::QByteArray;
    if(mysql(k))return binary?(bytes.isEmpty()?QString("X''"):"0x"+QString::fromLatin1(bytes.toHex())):bytes.isEmpty()?"''":"CONVERT(0x"+QString::fromLatin1(bytes.toHex())+" USING utf8mb4)";
    if(binary) {
        auto hex=QString::fromLatin1(bytes.toHex());
        if(k==K::SpannerPostgres)return "'\\x"+hex+"'::bytea";
        if(quesail::usesNativePostgres(k))return "decode('"+hex+"','hex')";
        if(k==K::SQLServer)return "0x"+hex;
        if(k==K::Oracle){if(bytes.size()>2000)fail("Oracle 二进制单元格超过当前 SQL 字面量导出上限，请使用专用 LOB 工具。");return "HEXTORAW('"+hex+"')";}
        return "X'"+hex+"'";
    }
    if(bytes.contains('\0')){if(k==K::SQLite)return "CAST(X'"+QString::fromLatin1(bytes.toHex())+"' AS TEXT)";fail("该数据库文本不能包含空字符");}
    if(k==K::Oracle && bytes.size()>3000)fail("Oracle 文本超过当前 SQL 字面量长度上限，请使用专用 LOB 工具。");
    auto text=QString::fromUtf8(bytes);text.replace("'","''");if(quesail::usesNativePostgres(k) || k==K::SpannerPostgres)text.replace("\\","\\\\");
    return (quesail::usesNativePostgres(k) || k==K::SpannerPostgres?"E'":k==K::SQLServer?"N'":"'")+text+"'";
}
void validName(const QString& name,K k) {
    if(name.trimmed().isEmpty() || name.contains(QChar::Null))fail("请填写有效表名");
    const bool postgres = usesNativePostgres(k) || isStreamingSql(k);
    const auto length = postgres || typedTableData(k) ? name.toUtf8().size() : name.size();
    const int limit = (k==K::Snowflake || k==K::DatabricksSql) ? 255 : k == K::YashanDb ? 64 : postgres ? 63 :
        (k == K::SQLServer || typedTableData(k)) ? 128 : 64;
    if (length > limit) fail("对象名称超过该数据库长度限制");
    if(mysql(k) && (name.contains('.') || name.contains('/') || name.contains('\\') || name.endsWith(' ')))fail("表名包含不支持的字符");
}
QueryResult checked(Database& db,const QString& sql,const Cancellation& cancel,QueryLimits limits={}) {
    if(cancel->load())fail("操作已停止");auto r=db.execute(sql,limits,cancel);
    if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("结果超过安全读取上限，操作未使用不完整数据");return r;
}
QString rewriteCreate(const QString& ddl,const QString& newName,K k,bool index=false,const QString& newTable={}) {
    auto bytes=ddl.toUtf8();auto lexed=sql::lex(std::string_view(bytes.constData(),bytes.size()),
        (k == K::PolarDbX || k == K::TdSql || k == K::GoldenDb) ? sql::Dialect::MySQL : sql::Dialect::SQLite);
    if(!lexed.diagnostics.empty())fail("原始建表 SQL 无法读取");
    auto tokens=lexed.tokens;
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](auto t){return t.kind==sql::TokenKind::Comment;}),tokens.end());
    auto word=[&](int i){return QString::fromUtf8(bytes.mid(tokens.at(i).begin,tokens.at(i).end-tokens.at(i).begin));};
    if(tokens.size()<4 || word(0).compare("CREATE",Qt::CaseInsensitive))fail("不支持此建表定义");
    int pos=1;if(index && word(pos).compare("UNIQUE",Qt::CaseInsensitive)==0)++pos;
    if(word(pos).compare(index?"INDEX":"TABLE",Qt::CaseInsensitive))fail("虚拟表或特殊表请使用 SQL 定义操作");
    ++pos;if(word(pos).compare("IF",Qt::CaseInsensitive)==0)pos+=3;
    if(pos>=int(tokens.size()))fail("建表定义缺少对象名");
    int end=pos;if(end+2<int(tokens.size()) && word(end+1)==".")end+=2;
    auto begin=tokens[pos].begin,finish=tokens[end].end;
    if (!index) {
        const auto prefix = k == K::PolarDbX || k == K::TdSql ? QString("CREATE TABLE ") : QString::fromUtf8(bytes.left(begin));
        return prefix + quoteIdentifier(newName,k) + QString::fromUtf8(bytes.mid(finish));
    }
    int on=end+1;if(on+2>=int(tokens.size()) || word(on).compare("ON",Qt::CaseInsensitive))fail("索引定义无法读取");
    ++on;int onEnd=on;if(onEnd+2<int(tokens.size()) && word(onEnd+1)==".")onEnd+=2;
    auto suffix=QString::fromUtf8(bytes.mid(tokens[onEnd].end));
    return QString::fromUtf8(bytes.left(begin))+quoteIdentifier(newName,k)+" ON "+quoteIdentifier(newTable,k)+suffix;
}
QString openTenBaseTablePlacement(const QString& ddl) {
    const auto tokens=design::tokens(ddl,K::OpenTenBase);
    int depth=0;
    for (qsizetype i=0;i+2<tokens.size();++i) {
        const auto& token=tokens[i];
        if (token.text=="(") { ++depth; continue; }
        if (token.text==")") { --depth; continue; }
        if (depth || token.text.compare("DISTRIBUTE",Qt::CaseInsensitive)!=0 ||
            tokens[i+1].text.compare("BY",Qt::CaseInsensitive)!=0)
            continue;
        const auto method=tokens[i+2].text.toUpper();
        if (!QStringList{"REPLICATION","ROUNDROBIN","SHARD","HASH","MODULO"}.contains(method))
            fail("此表使用高级分区方式，请使用 OpenTenBase 原生 SQL 转储。");
        for (qsizetype end=i+3;end<tokens.size();++end)
            if (tokens[end].text==";")
                return design::slice(ddl,token.begin,tokens[end].begin).trimmed();
        fail("未能完整读取 OpenTenBase 表的分布和节点组。");
    }
    fail("未能读取 OpenTenBase 表的分布方式。");
}

QStringList pgwireCopyDefinition(Database& db,const ConnectionProfile& profile,const CatalogNode& source,
                                 const CatalogNode& target,const Cancellation& cancel,QStringList& foreignKeys) {
    const auto kind=profile.driver;
    const bool ysql=kind==K::YugabyteDb;
    const auto table=tableQualifiedName(profile,source);
    const auto copy=tableQualifiedName(profile,target);
    const auto relation=literal(kind==K::IvorySql ? ivorySqlCatalogRelationName(source) : table,kind)+"::regclass";
    const PostgresCatalogNames names(kind);
    const auto catalog=checked(db,names.qualifyCatalogSql("SELECT c.relkind::text,c.relpersistence::text,c.relispartition,"
        "c.relrowsecurity,COALESCE(s.spcname,''),"
        "EXISTS(SELECT 1 FROM pg_catalog.pg_inherits i WHERE i.inhrelid=c.oid OR i.inhparent=c.oid),am.amname "
        "FROM pg_catalog.pg_class c LEFT JOIN pg_catalog.pg_tablespace s ON s.oid=c.reltablespace "
        "LEFT JOIN pg_catalog.pg_am am ON am.oid=c.relam WHERE c.oid=")+relation,cancel);
    const auto row=catalog.rows.value(0);
    const auto persistence=row.value(1).toString();
    if (row.value(0).toString()!="r" || (persistence!="p" && (ysql || persistence!="u")) || row.value(2).toBool() ||
        row.value(3).toBool() || row.value(5).toBool() || isSystemCatalogNode(kind,source))
        fail("仅复制独立的普通用户表。分区、继承或行级安全表请使用原生 SQL 转储。");
    QVector<QVariant> layout;
    if (ysql) {
        layout=checked(db,"SELECT num_tablets,num_hash_key_columns,is_colocated,"
            "pg_catalog.yb_is_database_colocated(false) FROM pg_catalog.yb_table_properties("+relation+")",cancel).rows.value(0);
        if (layout.size()!=4) fail("无法读取 YSQL 表的分片与共置设置。");
    }
    QString ddl=(persistence=="u" ? QString("CREATE UNLOGGED TABLE ") : "CREATE TABLE ")+copy+
        " (LIKE "+table+" INCLUDING ALL)";
    if (!ysql && kind!=K::OpenTenBase && !row.value(6).toString().isEmpty())
        ddl+=" USING "+quoteIdentifier(row.value(6).toString(),kind);
    if (layout.value(2).toBool() && !layout.value(3).toBool())
        fail("显式共置组中的表请使用 ysql_dump，以保留组成员关系。");
    if (layout.value(3).toBool())
        ddl+=layout.value(2).toBool() ? " WITH (COLOCATION = true)" : " WITH (COLOCATION = false)";
    if (!row.value(4).toString().isEmpty()) {
        if (layout.value(2).toBool()) fail("具有专用表空间的共置表请使用 ysql_dump。");
        ddl+=" TABLESPACE "+quoteIdentifier(row.value(4).toString(),kind);
    }
    if (!layout.value(2).toBool() && layout.value(0).toInt()>1) {
        if (layout.value(1).toInt()>0) ddl+=QString(" SPLIT INTO %1 TABLETS").arg(layout.value(0).toInt());
        else {
            const auto split=checked(db,"SELECT pg_catalog.yb_get_range_split_clause("+relation+")::text",cancel)
                .rows.value(0).value(0).toString().trimmed();
            if (!split.startsWith("SPLIT AT VALUES",Qt::CaseInsensitive)) fail("无法读取完整的范围分片边界，请使用 ysql_dump。");
            ddl+=' '+split;
        }
    }
    if (kind==K::OpenTenBase) {
        const auto native=checked(db,"SELECT pg_catalog.pg_get_tabledef("+relation+")",cancel);
        if (native.rows.size()!=1 || native.truncated || native.cellTruncated)
            fail("未能完整读取 OpenTenBase 建表定义。");
        ddl+=' '+openTenBaseTablePlacement(native.rows.front().value(0).toString());
    }
    QStringList statements{ddl};
    const auto sequences=checked(db,names.qualifyCatalogSql("SELECT a.attname,s.seqstart,s.seqincrement,s.seqmin,s.seqmax,s.seqcache,s.seqcycle,"
        "a.attnotnull AND pg_catalog.pg_get_expr(d.adbin,d.adrelid)=format('nextval(%L::regclass)',s.seqrelid::regclass::text) "
        "FROM pg_catalog.pg_depend dep JOIN pg_catalog.pg_sequence s ON s.seqrelid=dep.objid "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid=dep.refobjid AND a.attnum=dep.refobjsubid "
        "LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid=a.attrelid AND d.adnum=a.attnum "
        "WHERE dep.classid='pg_class'::regclass AND dep.refclassid='pg_class'::regclass AND dep.deptype='a' "
        "AND dep.refobjid=")+relation,cancel);
    for (const auto& sequence:sequences.rows) {
        if (!sequence.value(7).toBool()) fail("表使用自定义序列默认值或允许空值的序列列，请使用原生 SQL 转储。");
        const auto column="ALTER TABLE "+copy+" ALTER COLUMN "+quoteIdentifier(sequence.value(0).toString(),kind);
        statements << column+" DROP DEFAULT";
        statements << column+QString(" ADD GENERATED BY DEFAULT AS IDENTITY (START WITH %1 INCREMENT BY %2 MINVALUE %3 MAXVALUE %4 CACHE %5 %6)")
            .arg(sequence.value(1).toLongLong()).arg(sequence.value(2).toLongLong()).arg(sequence.value(3).toLongLong())
            .arg(sequence.value(4).toLongLong()).arg(sequence.value(5).toLongLong()).arg(sequence.value(6).toBool()?"CYCLE":"NO CYCLE");
    }
    // Table-local constraint names can be reused because the new table has its own namespace for checks and FKs.
    auto definition=readTableDefinition(db,profile,source,cancel);
    if (kind==K::Cloudberry) {
        if (definition.cloudberryDistribution.isEmpty()) fail("未能确认 Cloudberry 表的分布策略。");
        statements.front()+=' '+definition.cloudberryDistribution;
    }
    definition.node=target;
    definition.objects.erase(std::remove_if(definition.objects.begin(),definition.objects.end(),[](const auto& object){
        return object.kind!=TableObjectKind::ForeignKey;
    }),definition.objects.end());
    for (auto& object:definition.objects)
        if (object.referenceTable==source.object && (object.referenceSchema.isEmpty() || object.referenceSchema==source.schema))
            object.referenceTable=target.object;
    foreignKeys=tableObjectCreates(profile,{},definition);
    return statements;
}

QStringList definition(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel,const QString& destination={}) {
    if (isInterSystems(p.driver)) {
        if (!destination.isEmpty()) fail("复制表使用独立目标定义。");
        if (p.driver==K::Iris) return {interSystemsNativeDdl(db,node.schema,node.object,cancel)};
        const auto table=readInterSystemsTable(db,p,node,cancel,true);
        return {interSystemsTableDdl(p,table,node)};
    }
    if (p.driver==K::Materialize) {
        const auto table=readMaterializeTable(db,p,node,cancel,true);
        if (!destination.isEmpty() || table.rawSql.isEmpty()) fail("请选择原始 Materialize 表定义。");
        QStringList statements{table.rawSql};
        const auto relation=materializeQualifiedName(table.node);
        for (const auto& field : table.columns)
            if (!field.comment.isEmpty())
                statements<<"COMMENT ON COLUMN "+relation+"."+quoteIdentifier(field.name,p.driver)+" IS "+literal(field.comment,p.driver);
        if (!table.comment.isEmpty()) statements<<"COMMENT ON TABLE "+relation+" IS "+literal(table.comment,p.driver);
        for (const auto& index : table.objects)
            statements<<materializeCopyIndexSql(table.node,index.sql,table.node,index.name);
        return statements;
    }
    if (p.driver==K::RisingWave) {
        const auto table=readRisingWaveTable(db,p,node,cancel,true);
        if (!destination.isEmpty() || table.rawSql.isEmpty()) fail("请选择原始 RisingWave 表定义。");
        QStringList statements{risingWaveQualifiedDefinition(table.node,table.rawSql,table.node.object)};
        const auto relation=tableQualifiedName(p,table.node);
        for (const auto& index : table.objects) statements<<risingWaveIndexDefinition(index.sql,table.node,table.node,index.name);
        if (!table.comment.isEmpty()) statements<<"COMMENT ON TABLE "+relation+" IS "+literal(table.comment,p.driver);
        for (const auto& field : table.columns)
            if (!field.comment.isEmpty())
                statements<<"COMMENT ON COLUMN "+relation+"."+quoteIdentifier(field.name,p.driver)+" IS "+literal(field.comment,p.driver);
        return statements;
    }
    auto target=node;if(!destination.isEmpty())target.object=target.name=destination;
    if (isTrinoFamily(p.driver)) {
        if (!destination.isEmpty()) fail("Trino 表导出需要使用原始表名。");
        return {readTableDefinition(db,p,node,cancel,true).rawSql};
    }
    if (p.driver==K::Derby) {
        if (!destination.isEmpty()) fail("Derby 原生结构导出需要使用原表名。");
        return derbyTableStructure(db,p,node,cancel);
    }
    if (p.driver==K::HsqlDb) {
        if (!destination.isEmpty()) fail("HyperSQL 原生脚本导出需要使用原始表名。");
        return readHsqlStructure(db,node,cancel);
    }
    if (p.driver==K::QuestDb) {
        if (!destination.isEmpty())
            return {"CREATE TABLE " + questDbName(target) + " (LIKE " + questDbName(node) + ')'};
        return {readQuestDbTable(db,node,cancel,true).rawSql};
    }
    if (p.driver==K::DuckDb) {
        const auto table=readTableDefinition(db,p,node,cancel,true);
        if ((!node.database.isEmpty() && node.database!=table.node.database) || node.schema!=table.node.schema)
            fail("DuckDB 当前 Catalog 与表范围不一致。");
        if (table.rawSql.trimmed().isEmpty()) fail("未读取到 DuckDB 原生表定义。");
        auto prefix=table.node;
        prefix.object=destination.isEmpty()?node.object:destination;
        const auto targetName=tableQualifiedName(p,prefix);
        const auto replaceName=[&](const QString& ddl,bool index) {
            const auto bytes=ddl.toUtf8();
            auto parsed=sql::lex({bytes.constData(),size_t(bytes.size())},sql::Dialect::PostgreSQL);
            const auto& tokens=parsed.tokens;
            if (!parsed.diagnostics.empty() || tokens.size()<4) fail("无法识别 DuckDB 原生定义。");
            const auto text=[&](size_t i){return bytes.mid(tokens.at(i).begin,tokens.at(i).end-tokens.at(i).begin);};
            const auto targetEnd=[&](size_t i){
                while (i+2<tokens.size() && text(i+1)==".") i+=2;
                return i;
            };
            if (!index) {
                if (text(0).toUpper()!="CREATE" || text(1).toUpper()!="TABLE") fail("复制需要普通 DuckDB 表。");
                const auto end=targetEnd(2);
                return "CREATE TABLE "+targetName+QString::fromUtf8(bytes.mid(tokens[end].end));
            }
            const bool unique=text(1).toUpper()=="UNIQUE";
            const size_t first=unique?3:2;
            const auto end=targetEnd(first);
            if (end+2>=tokens.size() || text(end+1).toUpper()!="ON") fail("无法解析 DuckDB 索引所属表。");
            const auto name=design::unquote(QString::fromUtf8(text(end)));
            const auto safeName=destination.isEmpty()?name:destination+"_"+name;
            const auto tableEnd=targetEnd(end+2);
            return QString(unique?"CREATE UNIQUE INDEX ":"CREATE INDEX ")+quoteIdentifier(safeName,p.driver)+" ON "+
                targetName+QString::fromUtf8(bytes.mid(tokens[tableEnd].end));
        };
        QStringList ddl{replaceName(table.rawSql,false)};
        if (!table.comment.isEmpty()) ddl<<"COMMENT ON TABLE "+targetName+" IS "+literal(table.comment,p.driver);
        for (const auto& column:table.columns)
            if (!column.comment.isEmpty())
                ddl<<"COMMENT ON COLUMN "+targetName+"."+quoteIdentifier(column.name,p.driver)+" IS "+literal(column.comment,p.driver);
        for (const auto& object:table.objects)
            if (object.kind==TableObjectKind::Index && !object.constraint) {
                if (object.sql.isEmpty()) fail("DuckDB 索引原生定义不完整。");
                ddl<<replaceName(object.sql,true);
                if (!object.comment.isEmpty())
                    ddl<<"COMMENT ON INDEX "+quoteIdentifier(table.node.schema,p.driver)+"."+
                        quoteIdentifier(destination.isEmpty()?object.name:destination+"_"+object.name,p.driver)+
                        " IS "+literal(object.comment,p.driver);
            }
        return ddl;
    }
    if (p.driver==K::SapHana) {
        auto table=readHanaTable(db,p,node,cancel,true);
        if (!destination.isEmpty()) {
            target.schema=table.node.schema;
            return {QString(table.engine=="ROW"?"CREATE ROW TABLE ":"CREATE COLUMN TABLE ")+
                tableQualifiedName(p,target)+" LIKE "+tableQualifiedName(p,table.node)};
        }
        if (std::any_of(table.columns.cbegin(),table.columns.cend(),[](const auto& field) { return !field.protectedReason.isEmpty(); }))
            fail("已有生成字段需通过 SAP HANA 原生转储导出。");
        table.exists=false;
        for (auto& column : table.columns) column.originalName.clear();
        return tableChangeSql(p,{},table);
    }
    if (isSpanner(p.driver)) {
        if (!destination.isEmpty()) fail("此入口导出原始 Spanner 表定义。");
        return spannerTableDdl(db,p,node,cancel);
    }
    if (p.driver==K::Access) {
        const auto table=readAccessTable(db,node,cancel,true);
        if (!accessLocalTable(table.node)) fail("可重建的 Access SQL 导出需要本地表。");
        if (std::any_of(table.objects.cbegin(),table.objects.cend(),[](const auto& object){return object.kind==TableObjectKind::Check;}))
            fail("此表包含需通过 Access 文件保存的验证规则。请使用 CSV 导出其数据。");
        return accessTableDdl(table);
    }
    if (p.driver==K::ManticoreSearch) {
        const auto result=checked(db,definitionSql(p,node),cancel,{2,4*1024*1024,1024*1024});
        const auto ddl=result.rows.value(0).value(1).toString();
        if (result.rows.size()!=1 || result.truncated || result.cellTruncated || ddl.isEmpty() ||
            result.rows.front().value(0).toString()!=node.object)
            fail("Manticore 未返回完整的建表定义。");
        return {ddl};
    }
    if (p.driver==K::DatabricksSql) {
        if (!destination.isEmpty()) fail("复制 Databricks 表请使用 LIKE 或 DEEP CLONE。");
        const auto result=checked(db,databricksDefinitionSql(p,node),cancel,{2,8*1024*1024,1024*1024});
        if (result.rows.size()!=1 || result.rows.front().value(0).toString().isEmpty())
            fail("Databricks 未返回完整表定义。");
        return {result.rows.front().value(0).toString()};
    }
    if (p.driver==K::Snowflake) {
        if (!destination.isEmpty()) fail("Snowflake 复制应使用原生 CLONE 或 LIKE。");
        const auto result=checked(db,snowflakeDefinitionSql(p,node),cancel,{2,4*1024*1024,1024*1024});
        const auto ddl=result.rows.value(0).value(0).toString();
        if (ddl.isEmpty() || result.rows.size()!=1 || result.truncated || result.cellTruncated)
            fail("Snowflake 未返回完整的表定义。");
        return {ddl};
    }
    if(p.driver==K::SQLite) {
        const auto schema=quoteIdentifier(node.schema.isEmpty()?"main":node.schema,p.driver);
        auto r=checked(db,"SELECT sql FROM "+schema+".sqlite_schema WHERE type='table' AND name="+literal(node.object,p.driver),cancel);
        if(r.rows.size()!=1)fail("未读取到表定义");QStringList statements;
        statements<<rewriteCreate(r.rows[0][0].toString(),target.object,p.driver);
        r=checked(db,"SELECT name,sql FROM "+schema+".sqlite_schema WHERE type='index' AND tbl_name="+literal(node.object,p.driver)+" AND sql IS NOT NULL ORDER BY name",cancel);
        int count=0;for(auto row:r.rows)statements<<rewriteCreate(row[1].toString(),destination.isEmpty()?row[0].toString():destination+"_idx_"+QString::number(++count),p.driver,true,target.object);
        return statements;
    }
    if(mysql(p.driver)) {
        if (!destination.isEmpty() && p.driver != K::PolarDbX && p.driver != K::TdSql && p.driver != K::GoldenDb)
            return {"CREATE TABLE " + tableQualifiedName(p,target) + " LIKE " + tableQualifiedName(p,node)};
        const auto result = checked(db,"SHOW CREATE TABLE " + tableQualifiedName(p,node),cancel);
        const auto ddl = result.rows.value(0).value(1).toString();
        if (ddl.isEmpty()) fail("未读取到表定义");
        return {destination.isEmpty() ? ddl : rewriteCreate(ddl,destination,p.driver)};
    }
    if (p.driver==K::Doltgres && !destination.isEmpty()) {
        auto definition=readTableDefinition(db,p,node,cancel);
        if (definition.columns.isEmpty()) fail("未读取到表结构。");
        definition.node=target;
        for (const auto& column:definition.columns) {
            if (!column.protectedReason.isEmpty() || column.autoIncrement ||
                column.defaultExpression.contains("nextval",Qt::CaseInsensitive))
                fail("此表的生成字段或序列需要显式迁移，请使用 SQL 转储。");
        }
        int index=0;
        for (auto& object:definition.objects) {
            if (object.kind==TableObjectKind::Trigger || !object.protectedReason.isEmpty())
                fail("此表包含触发器或高级约束，请使用 SQL 转储。");
            if (object.kind==TableObjectKind::Index)
                object.name=QString("quesail_%1_%2").arg(QUuid::createUuid().toString(QUuid::Id128)).arg(++index);
            if (object.kind==TableObjectKind::Index && !object.sql.isEmpty()) object.sql.clear();
            if (object.kind==TableObjectKind::ForeignKey && object.referenceTable==node.object &&
                (object.referenceSchema.isEmpty() || object.referenceSchema==node.schema))
                object.referenceTable=target.object;
        }
        definition.primaryKeyName.clear();
        QStringList statements{createTableSql(p,definition)};
        statements<<tableObjectCreates(p,{},definition);
        return statements;
    }
    if ((quesail::usesNativePostgres(p.driver) || usesGaussJdbc(p.driver)) && !destination.isEmpty()) {
        QStringList statements{"CREATE TABLE " + tableQualifiedName(p,target) + " (LIKE " +
                               tableQualifiedName(p,node) + " INCLUDING ALL)"};
        if (p.driver==K::TimescaleDb) {
            const auto info=readTimescaleHypertable(db,node,cancel);
            if (info.exists) {
                statements << timescalePartitionSql(target,info.dimensions,info.extensionSchema);
                for (const auto& space:info.tablespaces)
                    statements << "SELECT " + quoteIdentifier(info.extensionSchema,p.driver) + ".attach_tablespace(" +
                        literal(space,p.driver) + ',' + literal(tableQualifiedName(p,target),p.driver) + "::regclass,true)";
            }
        }
        return statements;
    }
    if(copiesCatalogTable(p.driver) && !destination.isEmpty()){
        auto base = readTableDefinition(db, p, node, cancel);
        if (base.columns.isEmpty() || (p.driver == K::YashanDb && base.engine != "HEAP") ||
            base.node.tableProperties.value("partitionedTable").toBool() ||
            base.node.tableProperties.value("db2SpecialTable").toBool() ||
            std::any_of(base.columns.cbegin(), base.columns.cend(), [&](const auto& column) {
                return !column.protectedReason.isEmpty() || ((p.driver == K::Dameng || p.driver == K::Db2) && column.autoIncrement);
            }) || std::any_of(base.objects.cbegin(), base.objects.cend(), [](const auto& object) {
                return !object.protectedReason.isEmpty() || object.kind == TableObjectKind::Trigger;
            }))
            fail("此表含有需要单独迁移的结构，请先导出原生 DDL。");
        base.node = target;
        base.exists = false;
        const auto prefix = "NDG_" + QString::fromLatin1(QCryptographicHash::hash(
            (node.schema + '/' + destination).toUtf8(), QCryptographicHash::Sha256).toHex().left(18)).toUpper();
        if (!base.primaryKeyName.isEmpty()) base.primaryKeyName = prefix + "_PK";
        int ordinal = 0;
        for (auto& object : base.objects) {
            object.name = prefix + '_' + QString::number(++ordinal);
            object.originalName.clear();
            if (object.kind == TableObjectKind::ForeignKey && object.referenceTable == node.object &&
                (object.referenceSchema.isEmpty() || object.referenceSchema == node.schema))
                object.referenceTable = destination;
        }
        QStringList scripts{createTableSql(p, base)};
        scripts << tableObjectCreates(p, {}, base) << tablePropertySql(p, {}, base);
        return scripts;
    }
    if (p.driver == K::Db2) {
        const auto base = readTableDefinition(db,p,node,cancel);
        if (base.columns.isEmpty() || base.node.tableProperties.value("db2SpecialTable").toBool() ||
            std::any_of(base.columns.cbegin(),base.columns.cend(),[](const auto& column) {
                return !column.protectedReason.isEmpty() || column.autoIncrement;
            }) ||
            std::any_of(base.objects.cbegin(),base.objects.cend(),[](const auto& object) {
                return !object.protectedReason.isEmpty() || object.kind == TableObjectKind::Trigger;
            }))
            fail("此 Db2 表包含特殊结构，完整定义请使用 Schema 原生 SQL 转储。");
        QStringList statements{createTableSql(p,base)};
        statements << tableObjectCreates(p,{},base) << tablePropertySql(p,{},base);
        return statements;
    }
    if (usesSchemaOnlyJdbc(p.driver) && destination.isEmpty()) {
        const auto base = readTableDefinition(db, p, node, cancel);
        if (base.rawSql.trimmed().isEmpty()) fail("服务器未提供此表的原生建表定义。");
        QStringList statements{base.rawSql};
        // Native table DDL already includes constrained keys.
        const auto owner = literal(base.node.schema, p.driver);
        const auto name = literal(base.node.object, p.driver);
        const auto indexes = checked(db,
            "SELECT SYS.DBMS_METADATA.GET_DDL('INDEX',i.index_name,i.owner) FROM SYS.ALL_INDEXES i "
            "WHERE i.table_owner=" + owner + " AND i.table_name=" + name +
            QString(p.driver == K::Dameng ? " AND i.generated='N'" : "") +
            " AND NOT EXISTS (SELECT 1 FROM SYS.ALL_CONSTRAINTS c "
            "WHERE c.index_owner=i.owner AND c.index_name=i.index_name) ORDER BY i.index_name",
            cancel, {5000,16 * 1024 * 1024,1024 * 1024});
        for (const auto& row : indexes.rows) {
            const auto ddl = row.value(0).toString().trimmed();
            if (ddl.isEmpty()) fail("索引定义不可见。");
            statements << ddl;
        }
        if (!base.comment.isEmpty()) statements << "COMMENT ON TABLE " + tableQualifiedName(p, base.node) +
            " IS " + literal(base.comment, p.driver);
        for (const auto& column : base.columns) {
            if (!column.comment.isEmpty())
                statements << "COMMENT ON COLUMN " + tableQualifiedName(p, base.node) + "." +
                    quoteIdentifier(column.name, p.driver) + " IS " + literal(column.comment, p.driver);
        }
        return statements;
    }
    if(usesOracleSql(p.driver) && destination.isEmpty()){
        QueryLimits limits;limits.maxCellBytes=1024*1024;
        auto r=checked(db,"SELECT DBMS_METADATA.GET_DDL('TABLE',"+literal(node.object,p.driver)+", "+literal(node.schema,p.driver)+") FROM dual",cancel,limits);if(r.rows.isEmpty())fail("未读取到 Oracle 建表定义");QStringList statements{r.rows[0][0].toString().trimmed()};
        r=checked(db,"SELECT DBMS_METADATA.GET_DDL('INDEX',i.index_name,i.owner) FROM all_indexes i WHERE i.table_owner="+literal(node.schema,p.driver)+" AND i.table_name="+literal(node.object,p.driver)+" AND NOT EXISTS (SELECT 1 FROM all_constraints c WHERE c.index_owner=i.owner AND c.index_name=i.index_name)",cancel,limits);for(auto row:r.rows)statements<<row[0].toString().trimmed();return statements;
    }
    // A field-only reconstruction could silently omit constraints, defaults or
    // indexes. Until a complete serializer exists, do not export such a script.
    fail("此引擎的完整结构脚本尚未接通；可使用设计表和数据 CSV 导出。");
}
QByteArray csvValue(const QVariant& v) {
    if(!v.isValid())return "\\N";
    auto bytes=v.userType()==QMetaType::QByteArray?"base64:"+v.toByteArray().toBase64():v.toString().toUtf8();bytes.replace("\"","\"\"");return '"'+bytes+'"';
}
struct CsvField {QByteArray value;bool quoted=false;};
bool csvRow(QFile& file,QVector<CsvField>& row,const Cancellation& cancel) {
    row.clear();CsvField field;bool inQuotes=false,closed=false,started=false;int bytes=0;
    while(!file.atEnd()) {
        if(++bytes>8*1024*1024)fail("CSV 单行超过 8 MB");if((bytes%1024)==0 && cancel->load())fail("操作已停止");
        char c;if(!file.getChar(&c))fail(file.errorString());started=true;
        if(inQuotes){if(c=='"'){if(file.peek(1)=="\""){file.getChar(&c);field.value+='"';}else {inQuotes=false;closed=true;}}else field.value+=c;}
        else if(c==',' || c=='\r' || c=='\n') {
            row<<field;field={};closed=false;if(row.size()>512)fail("CSV 字段超过 512 列");
            if(c!=','){if(c=='\r' && file.peek(1)=="\n")file.getChar(&c);return true;}
        }else if(c=='"' && field.value.isEmpty() && !closed){inQuotes=true;field.quoted=true;}
        else {if(closed || c=='"')fail("CSV 引号或分隔格式无效");field.value+=c;}
        if(field.value.size()>1024*1024)fail("CSV 单元格超过 1 MB");
    }
    if(inQuotes)fail("CSV 引号未闭合");if(!started)return false;row<<field;return true;
}
QString decode(const QByteArray& bytes){auto text=QString::fromUtf8(bytes);if(text.toUtf8()!=bytes)fail("文件必须为有效 UTF-8 编码");return text;}

QVector<DataRowChange> readKeyedCsv(const TableTask& task, const TableDefinition& schema, const Cancellation& cancel) {
    QFile file(task.path);
    if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
    if (file.size()>64*1024*1024) fail("单次 CSV 导入最多 64 MiB，请分割文件后导入。");
    if (file.peek(3)==QByteArray::fromHex("efbbbf")) file.read(3);
    QVector<CsvField> fields;
    if (!csvRow(file,fields,cancel)) fail("CSV 文件为空。");
    QVector<int> positions;
    for (const auto& field:fields) {
        const auto name=decode(field.value);
        const auto it=std::find_if(schema.columns.cbegin(),schema.columns.cend(),[&](const auto& column) {
            return column.name==name;
        });
        if (it==schema.columns.cend()) fail("CSV 字段不存在："+name);
        const auto index=int(it-schema.columns.cbegin());
        if (positions.contains(index)) fail("CSV 字段重复："+name);
        if (!it->protectedReason.isEmpty()) fail("CSV 含有只读或需要原生导入的字段："+name);
        positions << index;
    }
    for (const auto key:primaryKeyColumns(schema))
        if (!positions.contains(key)) fail("CSV 缺少主键字段 "+schema.columns[key].name+"。");
    QVector<DataRowChange> rows;
    while (csvRow(file,fields,cancel)) {
        if (cancel->load()) fail("操作已停止。");
        if (fields.size()!=positions.size()) fail(QString("CSV 第 %1 行字段数量不一致。").arg(rows.size()+2));
        if (rows.size()>=task.maxRows) fail("CSV 超过本次最大导入行数。");
        DataRowChange row;
        row.state=DataRowState::Inserted;
        row.values.resize(schema.columns.size());
        for (int i=0; i<positions.size(); ++i) {
            const auto column=positions[i];
            const auto& field=fields[i];
            row.touched.insert(column);
            if (!field.quoted && field.value=="\\N") continue;
            if (schema.columns[column].type.compare("blob",Qt::CaseInsensitive)==0 ||
                schema.columns[column].type.compare("bytea",Qt::CaseInsensitive)==0 ||
                schema.columns[column].type.startsWith("VARBINARY", Qt::CaseInsensitive)) {
                if (!field.value.startsWith("base64:")) fail("CSV 二进制值需要 base64: 前缀。");
                const auto decoded=QByteArray::fromBase64Encoding(field.value.mid(7),QByteArray::AbortOnBase64DecodingErrors);
                if (!decoded) fail("CSV 中有无效的 base64: 值。");
                row.values[column]=decoded.decoded;
            } else row.values[column]=decode(field.value);
        }
        rows << std::move(row);
    }
    return rows;
}
TableTaskResult postgresDump(const ConnectionProfile& p,const TableTask& task,const Cancellation& cancel,const TaskProgressCallback& progress) {
    TableTaskResult out;auto db=connectDatabase(p);auto version=db->serverVersion();db.reset();const auto major=version.section('.',0,0).section(' ',0,0);QString executable=QStandardPaths::findExecutable("pg_dump");
#ifdef Q_OS_MACOS
    {auto candidate=QString("/opt/homebrew/opt/postgresql@%1/bin/pg_dump").arg(major);if(QFileInfo(candidate).isExecutable())executable=candidate;}
#endif
    if(executable.isEmpty())fail("请安装 PostgreSQL 官方客户端并将 pg_dump 加入 PATH。");if(task.path.isEmpty())fail("请选择输出文件");
    QSaveFile file(task.path);if(!file.open(QIODevice::WriteOnly))fail(file.errorString());
    auto escape=[](QString s){if(s.contains(QChar::Null))fail("连接字段包含空字符");s.replace("\\","\\\\");s.replace("'","\\'");return "'"+s+"'";};
    auto connection="host="+escape(p.host)+" port="+QString::number(p.port)+" user="+escape(p.user)+" dbname="+escape(p.database)+" sslmode="+(p.tls?"require":"disable")+" connect_timeout=5";
    QStringList args={"--dbname",connection,"--table",tableQualifiedName(p,task.node),"--no-owner","--no-privileges","--column-inserts","--no-password"};if(!task.withData)args<<"--schema-only";
    QProcess process;auto environment=QProcessEnvironment::systemEnvironment();environment.insert("PGPASSWORD",p.password);environment.insert("PGAPPNAME","Quesail table export");process.setProcessEnvironment(environment);process.start(executable,args);if(!process.waitForStarted(5000))fail(process.errorString());QByteArray errors;
    auto drain=[&]{while(process.bytesAvailable()>0){auto bytes=process.read(64*1024);if(file.write(bytes)!=bytes.size()){process.kill();process.waitForFinished(2000);fail(file.errorString());}}auto error=process.readAllStandardError();errors=(errors+error).right(64*1024);if(progress)progress({file.pos(),0,TaskUnit::Bytes,"正在转储 SQL"});};
    while(process.state()!=QProcess::NotRunning){if(cancel->load()){process.kill();process.waitForFinished(2000);out.cancelled=true;fail("导出已停止，原文件未覆盖。");}process.waitForReadyRead(100);drain();}drain();
    if(process.exitStatus()!=QProcess::NormalExit || process.exitCode()!=0)fail(QString::fromUtf8(errors));if(cancel->load())fail("导出已停止");if(!file.commit())fail(file.errorString());out.applied=true;out.report="已使用 PostgreSQL 官方 pg_dump 保存完整表脚本。";return out;
}
QString pageSql(const ConnectionProfile& p,const CatalogNode& n,qint64 offset,
                const QStringList& ordering = {}, const QStringList& columns = {}) {
    if (isInterSystems(p.driver))
        return interSystemsPageSql(columns," FROM "+interSystemsRelationName(n,p.driver),ordering,offset,250);
    auto sql="SELECT " + (columns.isEmpty() ? "*" : columns.join(", ")) + " FROM "+tableQualifiedName(p,n);
    if(p.driver==K::SQLServer)return sql+" ORDER BY (SELECT NULL) OFFSET "+QString::number(offset)+" ROWS FETCH NEXT 250 ROWS ONLY";
    if (p.driver==K::Derby) {
        if (ordering.isEmpty()) fail("Derby 完整导出需要可稳定排序的字段。");
        return sql+" ORDER BY "+ordering.join(", ")+QString(" OFFSET %1 ROWS FETCH NEXT 250 ROWS ONLY").arg(offset);
    }
    if (p.driver==K::Ignite3) {
        if (ordering.isEmpty()) fail("Ignite 3 完整导出需要可稳定排序的主键。");
        return sql+" ORDER BY "+ordering.join(", ")+QString(" LIMIT 250 OFFSET %1").arg(offset);
    }
    if (p.driver == K::Db2)
        return sql + " AS NDG_SOURCE ORDER BY " +
            (ordering.isEmpty() ? QString("RID_BIT(NDG_SOURCE)") : ordering.join(", ")) +
            " OFFSET " + QString::number(offset) + " ROWS FETCH NEXT 250 ROWS ONLY";
    if(typedTableData(p.driver))return sql+" ORDER BY ROWID OFFSET "+QString::number(offset)+" ROWS FETCH NEXT 250 ROWS ONLY";
    if (p.driver==K::Redshift) {
        if (ordering.isEmpty()) fail("Redshift 整表导出需要可完整排序的字段。");
        return sql+" ORDER BY "+ordering.join(", ")+QString(" LIMIT 250 OFFSET %1").arg(offset);
    }
    if (p.driver==K::XuguDb) {
        sql+=" ORDER BY "+(ordering.isEmpty()?QString("ROWID"):ordering.join(", "));
        return sql+QString(" LIMIT 250 OFFSET %1").arg(offset);
    }
    if (usesVerifiedJdbcBaseTables(p.driver)) {
        sql+=" ORDER BY "+(ordering.isEmpty()?QString("ROWID"):ordering.join(", "));
        return sql+QString(" OFFSET %1 ROWS FETCH NEXT 250 ROWS ONLY").arg(offset);
    }
    if (usesInformixObjectCatalog(p.driver)) {
        sql.insert(7,informixPageClause(offset,250));
        if (!ordering.isEmpty()) sql+=" ORDER BY "+ordering.join(", ");
        return sql;
    }
    if (p.driver == K::Firebird) {
        if (ordering.isEmpty()) sql += " ORDER BY RDB$DB_KEY";
        else sql += " ORDER BY "+ordering.join(", ");
        return sql+" ROWS "+QString::number(offset+1)+" TO "+QString::number(offset+250);
    }
    if (p.driver==K::Access) {
        return sql+(ordering.isEmpty() ? QString{} : " ORDER BY "+ordering.join(", "))+
            QString(" OFFSET %1 ROWS FETCH NEXT 250 ROWS ONLY").arg(offset);
    }
    if (p.driver==K::ManticoreSearch) {
        if (offset>999750) fail("搜索表超过当前导出的最大分页窗口。");
        return sql+(ordering.isEmpty() ? QString{} : " ORDER BY "+ordering.join(", "))+
            QString(" LIMIT %1,250 OPTION max_matches=%2").arg(offset).arg(qMax<qint64>(1000,offset+250));
    }
    if (p.driver == K::DuckDb) sql += " ORDER BY ALL";
    if (!ordering.isEmpty()) sql += " ORDER BY " + ordering.join(", ");
    if (p.driver==K::QuestDb) return sql + QString(" LIMIT %1,%2").arg(offset).arg(offset+250);
    return sql+" LIMIT 250 OFFSET "+QString::number(offset);
}
TableTaskResult runGenericJdbcTableTask(const ConnectionProfile& p,const TableTask& task,
                                        const Cancellation& cancel,const TaskProgressCallback& progress) {
    TableTaskResult out;
    auto db=connectDatabase(p);
    const auto names=readGenericJdbcNames(*db,cancel);
    const auto table=readGenericJdbcTable(*db,task.node,cancel);
    const auto target=names.relation(table.node);
    if (cancel->load()) fail("操作已停止。");
    if (task.action==A::CountRows) {
        out.result=checked(*db,"SELECT COUNT(*) FROM "+target,cancel,{1,2048,128});
        if (out.result.truncated || out.result.cellTruncated || out.result.rows.size()!=1 ||
            out.result.rows.front().size()!=1)
            fail("JDBC 未返回完整行数。");
        bool valid=false;
        out.rows=out.result.rows.front().front().toLongLong(&valid);
        if (!valid || out.rows<0) fail("JDBC 返回无效行数。");
        out.applied=true;
        out.report=QString("共有 %1 行。").arg(out.rows);
        return out;
    }
    if (task.action==A::ImportCsv) {
        if (task.path.isEmpty() || task.maxRows<1 || !genericJdbcTableCanEdit(p,names,table))
            fail("通用 JDBC 导入需要支持事务编辑的用户表和 CSV 文件。");
        auto input=task;
        input.maxRows=qMin(input.maxRows,1000);
        const auto changes=readKeyedCsv(input,table,cancel);
        if (changes.isEmpty()) fail("CSV 没有可导入的数据。");
        if (progress) progress({0,changes.size(),TaskUnit::Rows,"正在校验并写入 JDBC 记录"});
        const auto saved=writeGenericJdbcRows(*db,p,table,changes,cancel);
        out.error=saved.error;
        out.cancelled=saved.cancelled;
        out.rolledBack=saved.rolledBack;
        out.commitUnknown=saved.commitUnknown;
        out.rows=saved.inserted;
        out.applied=!out.cancelled && out.error.isEmpty() && out.rows==changes.size();
        if (out.applied) out.report=QString("已导入 %1 行。").arg(out.rows);
        return out;
    }
    if (task.action==A::DeleteRows) {
        if (!genericJdbcTableCanEdit(p,names,table)) fail("清空需要支持事务编辑的用户表。");
        bool begun=false, committing=false;
        try {
            db->setJdbcSerializable(cancel);
            const auto started=db->transaction(TransactionAction::Begin,cancel);
            if (started.cancelled || !started.error.isEmpty()) fail(started.error.isEmpty()?QString("操作已停止。"):started.error);
            begun=true;
            if (readGenericJdbcTable(*db,task.node,cancel).columns!=table.columns)
                fail("JDBC 目标表结构已变化，请刷新后重试。");
            const auto result=checked(*db,"DELETE FROM "+target,cancel,{1,2048,128});
            if (!result.columns.isEmpty() || result.affectedRows<0 || !result.moreResults.isEmpty())
                fail("JDBC 未确认清空影响的行数。");
            if (cancel->load()) fail("操作已停止。");
            committing=true;
            const auto finished=db->transaction(TransactionAction::Commit,cancel);
            if (finished.cancelled || !finished.error.isEmpty())
                fail(finished.error.isEmpty()?QString("清空提交未确认。"):finished.error);
            out.rows=result.affectedRows;
            out.applied=true;
            out.report=QString("已删除 %1 行。").arg(out.rows);
        } catch (const std::exception& error) {
            out.error=QString::fromUtf8(error.what());
            out.cancelled=cancel->load();
            if (begun) {
                try {
                    const auto rollback=db->transaction(TransactionAction::Rollback,cancellation());
                    out.rolledBack=!committing && !rollback.cancelled && rollback.error.isEmpty();
                } catch (const std::exception&) {}
                out.commitUnknown=committing || !out.rolledBack;
            }
        }
        return out;
    }

    if (task.path.isEmpty()) fail("请选择输出文件。");
    // Generic JDBC URLs can refer to an embedded database even when their
    // connection profile has no database file field. Never replace an existing file.
    if (QFileInfo::exists(task.path)) fail("请选择新的输出文件名，避免覆盖 JDBC 驱动使用的文件。");
    if (task.action==A::Dictionary) {
        QSaveFile file(task.path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const auto escape=[](QString text) {
            return text.replace("|","\\|").replace('\r',' ').replace('\n',' ');
        };
        const auto write=[&](const QString& text) {
            if (cancel->load()) fail("操作已停止。");
            const auto bytes=text.toUtf8();
            if (file.write(bytes)!=bytes.size()) fail(file.errorString());
        };
        write("# "+escape(table.node.object)+"\n\n| 字段 | 类型 | 可空 | 主键顺序 | 默认值 | 注释 |\n"
              "| --- | --- | --- | --- | --- | --- |\n");
        for (const auto& column:table.columns)
            write("| "+escape(column.name)+" | "+escape(column.type)+" | "+(column.nullable?"是":"否")+" | "+
                QString::number(column.primaryKey)+" | "+escape(column.defaultExpression)+" | "+escape(column.comment)+" |\n");
        if (cancel->load() || !file.commit()) fail(cancel->load()?QString("导出已停止。"):file.errorString());
        out.applied=true;
        out.report="已导出 JDBC 数据字典。";
        return out;
    }
    if (task.action!=A::ExportCsv || task.maxRows<1) fail("通用 JDBC 数据工具请求无效。");
    QStringList columns, declared;
    for (const auto& column:table.columns) {
        columns<<names.identifier(column.name);
        declared<<column.name;
    }
    const int maxRows=qMin(task.maxRows,50000);
    if (progress) progress({0,0,TaskUnit::Rows,"正在读取完整 JDBC 表数据"});
    const auto page=db->executeJdbcPage("SELECT "+columns.join(", ")+" FROM "+target,{},0,
        {maxRows+1,48*1024*1024,1024*1024},cancel);
    if (page.cancelled || cancel->load()) fail("导出已停止。");
    if (!page.error.isEmpty()) fail(page.error);
    if (page.columns!=declared) fail("JDBC 表字段在导出期间发生变化。");
    if (page.truncated || page.cellTruncated || page.rows.size()>maxRows)
        fail("数据超过 JDBC 导出的行数或缓存上限，请缩小查询范围后导出。");
    QSaveFile file(task.path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    const auto write=[&](const QByteArray& bytes) {
        if (cancel->load()) fail("导出已停止。");
        if (file.write(bytes)!=bytes.size()) fail(file.errorString());
    };
    const auto csvLine=[&](const QVector<QVariant>& row) {
        QByteArray record;
        for (int i=0;i<row.size();++i) {
            if (i) record+=',';
            record+=csvValue(row[i]);
        }
        write(record+"\r\n");
    };
    QVector<QVariant> headings;
    for (const auto& name:declared) headings<<name;
    csvLine(headings);
    for (const auto& row:page.rows) csvLine(row);
    if (cancel->load() || !file.commit()) fail(cancel->load()?QString("导出已停止。"):file.errorString());
    out.rows=page.rows.size();
    out.applied=true;
    out.report=QString("已导出 %1 行。").arg(out.rows);
    return out;
}

}
QString tableActionName(A a) {
    switch(a){case A::Rename:return "重命名表";case A::Drop:return "删除表";case A::DeleteRows:return "清空表";case A::Truncate:return "截断表";case A::CopyStructure:return "复制表（仅结构）";case A::CopyData:return "复制表（结构和数据）";case A::CountRows:return "获取行的总数";case A::Analyze:return "分析表";case A::Check:return "检查表";case A::Optimize:return "优化表";case A::Repair:return "修复表";case A::ExportCsv:return "导出向导";case A::ExportSql:return "转储 SQL 文件";case A::Dictionary:return "数据字典";case A::ImportCsv:return "导入向导";case A::GenerateData:return "数据生成";case A::GrantPrivileges:return "设置权限";case A::TablePrivileges:return "查看权限";case A::ReverseModel:return "逆向表到模型";case A::BuildBI:return "创建 BI 工作区";}return {};
}
bool tableActionWrites(A a){return a==A::Rename || a==A::Drop || a==A::DeleteRows || a==A::Truncate || a==A::CopyData || a==A::CopyStructure || a==A::ImportCsv || a==A::Analyze || a==A::Optimize || a==A::Repair || a==A::GenerateData || a==A::GrantPrivileges;}
bool tableActionRunsInBackground(A action) {
    return action == A::ImportCsv || action == A::ExportCsv || action == A::ExportSql ||
           action == A::GenerateData || action == A::Dictionary;
}
bool supportsTableAction(K k,A a) {
    if (isGenericJdbc(k))
        return a==A::CountRows || a==A::DeleteRows || a==A::ExportCsv || a==A::ImportCsv || a==A::Dictionary;
    if (isInterSystems(k))
        return a!=A::Repair && a!=A::Optimize && a!=A::BuildBI;
    if (isStreamingSql(k))
        return a==A::Rename || a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::Check ||
            a==A::CopyStructure || a==A::CopyData || a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql ||
            a==A::Dictionary || a==A::TablePrivileges || a==A::GrantPrivileges || a==A::GenerateData;
    if(k==K::Unknown)return false;
    if (k==K::Ignite3) return a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::Dictionary ||
        a==A::CopyStructure || a==A::CopyData || a==A::ExportSql || a==A::ExportCsv || a==A::ImportCsv || a==A::GenerateData || a==A::ReverseModel;
    if (k==K::Ignite2) return a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::Dictionary ||
        a==A::CopyStructure || a==A::CopyData || a==A::ExportSql || a==A::ExportCsv || a==A::ImportCsv || a==A::GenerateData || a==A::ReverseModel || a==A::Analyze;
    if (k==K::Derby) return a!=A::Repair && a!=A::BuildBI;
    if (k==K::HsqlDb) return a!=A::Analyze && a!=A::Check && a!=A::Repair && a!=A::Optimize && a!=A::BuildBI;
    if (isH2Family(k)) return a!=A::Check && a!=A::Repair && a!=A::Optimize && a!=A::BuildBI;
    if (k==K::Dremio) return a==A::Drop || a==A::Truncate || a==A::DeleteRows || a==A::CountRows ||
        a==A::CopyStructure || a==A::CopyData || a==A::Dictionary || a==A::ExportCsv ||
        a==A::ExportSql || a==A::ImportCsv || a==A::Optimize || a==A::TablePrivileges ||
        a==A::GrantPrivileges || a==A::ReverseModel || a==A::GenerateData;
    if (isTrinoFamily(k)) return a==A::ExportCsv || a==A::ImportCsv || a==A::Dictionary ||
        a==A::CountRows || a==A::ExportSql || a==A::Rename || a==A::Drop || a==A::DeleteRows ||
        a==A::CopyStructure || a==A::CopyData || a==A::Analyze || a==A::TablePrivileges || a==A::GrantPrivileges ||
        a==A::GenerateData || a==A::ReverseModel;
    if (usesVerifiedJdbcBaseTables(k)) return a==A::DeleteRows || a==A::ExportCsv || a==A::ImportCsv ||
        a==A::CountRows || a==A::Dictionary;
    if (usesInformixObjectCatalog(k)) return a==A::DeleteRows || a==A::ExportCsv || a==A::ImportCsv ||
        a==A::CountRows || a==A::Dictionary;
    if(k==K::KwDb) return a!=A::Check && a!=A::Repair && a!=A::Optimize && a!=A::BuildBI && a!=A::Truncate;
    if (k==K::CnosDb) return a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::Dictionary ||
        a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql || a==A::CopyStructure || a==A::CopyData ||
        a==A::GenerateData;
    if (k==K::IoTDb) return a==A::Drop || a==A::Rename || a==A::DeleteRows || a==A::CountRows ||
        a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql || a==A::Dictionary ||
        a==A::CopyStructure || a==A::CopyData || a==A::GenerateData;
    if (k==K::Tdengine)
        return a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::Dictionary ||
            a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql || a==A::TablePrivileges || a==A::GrantPrivileges ||
            a==A::ReverseModel || a==A::GenerateData || a==A::CopyStructure || a==A::CopyData;
    if (k==K::QuestDb)
        return a==A::Rename || a==A::Drop || a==A::DeleteRows || a==A::Truncate ||
            a==A::CopyStructure || a==A::CopyData || a==A::CountRows || a==A::Optimize ||
            a==A::ExportCsv || a==A::ExportSql || a==A::Dictionary || a==A::ImportCsv ||
            a==A::GenerateData || a==A::TablePrivileges || a==A::GrantPrivileges || a==A::ReverseModel;
    if (k==K::Phoenix)
        return a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::Analyze || a==A::ImportCsv ||
            a==A::ExportCsv || a==A::ExportSql || a==A::CopyData || a==A::CopyStructure || a==A::GenerateData ||
            a==A::GrantPrivileges || a==A::TablePrivileges || a==A::Dictionary || a==A::ReverseModel;
    if (k==K::Exasol && a==A::Optimize) return true;
    if (k==K::Exasol && a==A::Analyze) return false;
    if (k==K::Teradata && a==A::Truncate)
        return false;
    if (hasAnalyticalJdbcWorkbench(k))
        return a!=A::Optimize && a!=A::Check && a!=A::Repair && a!=A::BuildBI && (a!=A::GenerateData || k==K::Vertica || k==K::Teradata || k==K::Exasol || k==K::GBase8a);
    if (hasOlapWorkbench(k)) return a!=A::Check && a!=A::Optimize && a!=A::Repair && a!=A::BuildBI && a!=A::ReverseModel;
    if (k==K::Databend)
        return a!=A::Analyze && a!=A::Check && a!=A::Repair && a!=A::BuildBI && a!=A::ReverseModel;
    if (k==K::ClickHouse)
        return a!=A::Analyze && a!=A::Repair && a!=A::BuildBI && a!=A::ReverseModel;
    if (k==K::DuckDb)
        return a!=A::Check && a!=A::Optimize && a!=A::Repair && a!=A::GrantPrivileges && a!=A::TablePrivileges;
    if (k==K::SapHana) return a!=A::Analyze && a!=A::Optimize && a!=A::Repair && a!=A::BuildBI;
    if (isSpanner(k))
        return a==A::Rename || a==A::Drop || a==A::DeleteRows || a==A::CountRows || a==A::CopyStructure || a==A::CopyData ||
            a==A::Check || a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql || a==A::Dictionary || a==A::TablePrivileges || a==A::GrantPrivileges || a==A::GenerateData;
    if (k==K::BigQuery)
        return a!=A::Analyze && a!=A::Optimize && a!=A::Repair;
    if (k==K::Access)
        return a==A::Rename || a==A::Drop || a==A::DeleteRows || a==A::CopyStructure || a==A::CopyData ||
            a==A::CountRows || a==A::Check || a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql ||
            a==A::GenerateData || a==A::Dictionary || a==A::ReverseModel;
    if (k==K::ManticoreSearch) return a!=A::Analyze && a!=A::Repair && a!=A::BuildBI;
    if (usesRemoteSqliteDialect(k)) return a==A::CountRows || a==A::ExportCsv || a==A::Dictionary;
    if (k==K::Db2) return a!=A::Repair;
    if (k==K::DatabricksSql || k==K::Hive) return a!=A::Check;
    if (usesTranswarpWarehouse(k)) return a!=A::Check && a!=A::Repair;
    if (usesSparkObjectDialect(k)) return a!=A::Check && a!=A::GrantPrivileges && a!=A::TablePrivileges;
    if (k==K::Impala) return a!=A::Check;
    if (k==K::Kylin) return a==A::CountRows || a==A::ExportCsv || a==A::Dictionary;
    if (k==K::Snowflake) return a!=A::Check && a!=A::Repair && a!=A::Optimize;
    if (isCqlFamily(k)) return a==A::ExportCsv || a==A::ImportCsv || a==A::ExportSql ||
        a==A::Dictionary || a==A::Truncate || a==A::GrantPrivileges || a==A::TablePrivileges ||
        a==A::ReverseModel || a==A::CopyStructure || a==A::CopyData || a==A::GenerateData ||
        (k==K::ScyllaDb && (a==A::Check || a==A::CountRows));
    if(a==A::GenerateData)
        return k==K::SQLite || usesPostgresJdbcBindings(k) || usesNativePostgres(k) || mysql(k) || typedTableData(k) || k==K::SQLServer;
    if(a==A::GrantPrivileges || a==A::TablePrivileges)return k!=K::SQLite;
    if(a==A::CopyData || a==A::CopyStructure)return k==K::SQLite || k==K::SQLServer || quesail::usesNativePostgres(k) || mysql(k) ||
        copiesCatalogTable(k) || usesPostgresJdbcBindings(k);
    if(a==A::ExportSql)return k==K::Firebird || k==K::SQLite || usesPostgresJdbcBindings(k) || k==K::SQLServer || quesail::usesNativePostgres(k) || typedTableData(k) || mysql(k);
    if ((k == K::CockroachDb || k==K::Doltgres) && a == A::Optimize) return false;
    if (k == K::Dolt && (a == A::Check || a == A::Repair || a == A::Optimize)) return false;
    if ((k == K::TdSql || k == K::GoldenDb) && a == A::Repair) return false;
    if (k == K::TiDB && (a == A::Repair || a == A::Optimize)) return false;
    if (k == K::OceanBase && a == A::Check) return false;
    if ((k == K::OceanBase || k == K::PolarDbMySql || k == K::PolarDbX) && a == A::Repair) return false;
    if(a==A::Repair)return mysql(k);
    if(a==A::Check)return k==K::SQLite || mysql(k) || k==K::SQLServer;
    if(a==A::Optimize)return k==K::SQLite || usesPostgresJdbcBindings(k) || quesail::usesNativePostgres(k) || mysql(k) || k==K::SQLServer;
    return true;
}
QString tableTaskSql(const ConnectionProfile& p,const TableTask& task) {
    if((task.node.kind!="table" && !(p.driver==K::IoTDb && !p.iotdbTable && task.node.kind=="iotdbDevice")) ||
        task.node.object.isEmpty())fail("请选择具体的表或设备");
    if(!supportsTableAction(p.driver,task.action))fail("此数据库尚未接通该操作");
    if (isGenericJdbc(p.driver)) {
        if (task.cascade || (p.readOnly && tableActionWrites(task.action))) fail("所选 JDBC 表不支持此操作。");
        return {};
    }
    if (isCqlFamily(p.driver) && (task.node.schema.isEmpty() || p.http.enabled ||
        isSystemKeyspace(task.node.schema) || task.node.tableProperties.value("indexStorageView").toBool()))
        fail("请选择 Cassandra 或 ScyllaDB 的普通用户表。");
    if (p.driver==K::Db2 && (task.node.schema.isEmpty() || p.http.enabled))
        fail("请选择具体的 Db2 Schema 和表。");
    if (p.driver==K::Db2 && p.readOnly && task.action==A::ExportSql && !task.withData)
        fail("Db2 原生结构导出需要可写的诊断目录会话。");
    const bool preview = task.action == A::GenerateData && task.generation.preview;
    if (isInterSystems(p.driver)) {
        const auto k=p.driver;
        const auto table=interSystemsRelationName(task.node,k);
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统关系仅供查看。");
        if (task.action==A::Rename) {
            if (task.targetName.isEmpty() || task.targetName.size()>128 || task.targetName.contains(QChar::Null) ||
                task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请输入新的有效表名。");
            return "ALTER TABLE "+table+" RENAME "+quoteIdentifier(task.targetName,k);
        }
        if (task.action==A::Drop) return "DROP TABLE "+table+(task.cascade?" CASCADE":" RESTRICT")+" %DELDATA";
        if (task.action==A::DeleteRows) return "DELETE FROM "+table;
        if (task.action==A::Truncate) return "TRUNCATE TABLE "+table;
        if (task.action==A::Analyze || task.action==A::Check) {
            if (isSystemCatalogNode(k,task.node) ||
                (k==K::Cache && (task.node.schema.contains('*') || task.node.object.contains('*'))))
                fail("请选择明确的用户表。");
            if (task.action==A::Analyze) {
                if (p.readOnly) fail("只读连接不能分析表统计信息。");
                return k==K::Iris ? "TUNE TABLE "+table : "-- 通过 Caché TuneTable 接口更新统计信息 "+table;
            }
            return "-- 通过 InterSystems 原生索引校验接口检查 "+table;
        }
        if (task.action==A::TablePrivileges)
            return "SELECT GRANTOR,GRANTEE,PRIVILEGE_TYPE,IS_GRANTABLE FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES "
                "WHERE TABLE_SCHEMA="+literal(task.node.schema,k)+" AND TABLE_NAME="+literal(task.node.object,k)+
                " ORDER BY GRANTEE,PRIVILEGE_TYPE";
        if (task.action==A::GrantPrivileges) return interSystemsTableGrantSql(p,task);
    }
    if (usesRemoteSqliteDialect(p.driver) && task.node.schema != "main")
        fail("请选择 main 中的 SQLite 表。");
    if (p.driver == K::ScyllaDb && task.node.tableProperties.value("scyllaCdcLog").toBool() &&
        (tableActionWrites(task.action) || task.action == A::ExportSql))
        fail("ScyllaDB CDC 日志由源表生成，可导出已读取的数据。");
    if(tableActionWrites(task.action) && p.readOnly && !preview)fail("只读连接不能执行此操作");
    const auto table=tableQualifiedName(p,task.node);
    const auto k=p.driver;
    if (k==K::Materialize) {
        if (task.node.schema.isEmpty() || (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)))
            fail("请选择 Materialize 用户 Schema 下的表。");
        if (task.action==A::Check) return "SHOW COLUMNS FROM "+table;
        if (task.action==A::Rename) return materializeObjectSql(task.node,false,task.targetName);
        if (task.action==A::Drop) return materializeObjectSql(task.node,true,{},task.cascade);
        if (task.action==A::TablePrivileges)
            return "SELECT unnest(o.privileges)::text AS privilege FROM mz_catalog.mz_objects o"
                " JOIN mz_catalog.mz_schemas s ON s.id=o.schema_id JOIN mz_catalog.mz_databases d ON d.id=s.database_id"
                " WHERE d.name=current_database() AND s.name="+literal(task.node.schema,k)+
                " AND o.name="+literal(task.node.object,k)+" AND o.type='table' ORDER BY privilege";
        if (task.action==A::GrantPrivileges) {
            if (task.grantee.trimmed().isEmpty() || task.grantee.contains(QChar::Null) || task.privileges.isEmpty() ||
                std::any_of(task.privileges.cbegin(),task.privileges.cend(),[](const auto& permission) {
                    return !QStringList{"SELECT","INSERT","UPDATE","DELETE"}.contains(permission);
                })) fail("请选择 Materialize 表权限和角色。");
            return QString(task.revoke ? "REVOKE " : "GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke ? " FROM " : " TO ")+quoteIdentifier(task.grantee,k);
        }
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请输入不同的目标表名。");
            return "-- 将读取 Materialize 原生表定义并创建 "+quoteIdentifier(task.targetName,k);
        }
    }
    if (k==K::RisingWave) {
        if (task.node.schema.isEmpty() || (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)))
            fail("请选择 RisingWave 用户 Schema 下的表。");
        if (task.action==A::Check) return "DESCRIBE "+table;
        if (task.action==A::Rename) {
            validName(task.targetName,k);
            return "ALTER TABLE "+table+" RENAME TO "+quoteIdentifier(task.targetName,k);
        }
        if (task.action==A::Drop) return "DROP TABLE "+table+(task.cascade ? " CASCADE" : "");
        if (task.action==A::TablePrivileges)
            return "SELECT unnest(t.acl) AS privilege FROM rw_catalog.rw_tables t JOIN rw_catalog.rw_schemas s ON s.id=t.schema_id "
                "WHERE s.name="+literal(task.node.schema,k)+" AND t.name="+literal(task.node.object,k)+" ORDER BY privilege";
        if (task.action==A::GrantPrivileges) {
            validName(task.grantee,k);
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                    [](const auto& permission){return !QStringList{"SELECT","INSERT","UPDATE","DELETE"}.contains(permission);}))
                fail("请选择 RisingWave 表权限。");
            return QString(task.revoke ? "REVOKE " : "GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke ? " FROM " : " TO ")+quoteIdentifier(task.grantee,k);
        }
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请输入不同的 RisingWave 目标表名。");
            return "-- 将从当前目录读取表结构，并以 "+quoteIdentifier(task.targetName,k)+" 为目标创建新表";
        }
    }
    if((p.driver == K::Dolt || p.driver == K::TdSql || p.driver == K::GoldenDb) && p.http.enabled)
        fail("此数据库的表工具需要直连或 SSH 会话。");
    if ((copiesCatalogTable(p.driver) || typedMySqlTableFiles(p.driver) || usesTypedPgwireValues(p.driver) ||
         hasGaussDatabaseNode(p.driver) || usesRenamedPostgresCatalog(p.driver) || p.driver==K::Snowflake || p.driver==K::DatabricksSql || isSpanner(p.driver) || p.driver==K::SapHana || usesHiveFieldDdl(p.driver) || usesSparkObjectDialect(p.driver) || p.driver==K::Impala) &&
        tableActionWrites(task.action) && !preview &&
        isSystemCatalogNode(p.driver, task.node))
        fail("不能通过此菜单修改系统表。");
    if(task.action == A::GenerateData && !preview && p.http.enabled)
        fail("HTTP 隧道不支持整批写入事务，请使用直连或 SSH");
    if((p.driver==K::SQLite && task.node.object.startsWith("sqlite_",Qt::CaseInsensitive)) || task.node.schema=="information_schema" || task.node.schema=="pg_catalog" || (quesail::usesNativePostgres(p.driver) && task.node.schema.startsWith("pg_")) || (p.driver==K::Oracle && (task.node.schema=="SYS" || task.node.schema=="SYSTEM")) || task.node.schema=="sys" || (mysql(p.driver) && QStringList{"mysql","sys","information_schema","performance_schema","oceanbase"}.contains(task.node.database,Qt::CaseInsensitive))) {if(tableActionWrites(task.action) && !preview)fail("不能通过此菜单修改系统表");}
    if (k==K::Ignite3 && (task.cascade || task.node.schema.isEmpty() ||
        (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node))))
        fail("请选择 Ignite 3 用户表。表删除使用原生 DROP TABLE。");
    if (k==K::Ignite2) {
        if (task.cascade || task.node.schema.isEmpty() || (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)))
            fail("请选择 Ignite 2 用户表。");
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请输入不同的 Ignite 2 目标表名。");
            return "-- 在核对缓存、字段、主键与索引后创建 "+quoteIdentifier(task.targetName,k);
        }
        if (task.action==A::Analyze) return "ANALYZE "+table;
    }
    if (k==K::Derby) {
        if (task.cascade || task.node.schema.isEmpty() ||
            (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)))
            fail("请选择 Derby 用户表；删除由原生依赖检查限制。");
        const auto schema=literal(task.node.schema,k);
        const auto name=literal(task.node.object,k);
        const auto arguments=schema+", "+name;
        if (task.action==A::Analyze) return "CALL SYSCS_UTIL.SYSCS_UPDATE_STATISTICS("+arguments+", NULL)";
        if (task.action==A::Optimize) return "CALL SYSCS_UTIL.SYSCS_COMPRESS_TABLE("+arguments+", 1)";
        if (task.action==A::Check) return "VALUES SYSCS_UTIL.SYSCS_CHECK_TABLE("+arguments+")";
        if (task.action==A::Rename) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请选择不同的目标表名。");
            return "RENAME TABLE "+table+" TO "+quoteIdentifier(task.targetName,k);
        }
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请选择不同的目标表名。");
            auto target=task.node;
            target.object=task.targetName;
            const auto to=tableQualifiedName(p,target);
            auto ddl="CREATE TABLE "+to+" AS SELECT * FROM "+table+" WITH NO DATA";
            if (task.action==A::CopyData) ddl+=";\nINSERT INTO "+to+" SELECT * FROM "+table;
            return ddl;
        }
        if (task.action==A::TablePrivileges)
            return "SELECT p.GRANTOR,p.GRANTEE,p.SELECTPRIV,p.INSERTPRIV,p.UPDATEPRIV,p.DELETEPRIV,p.REFERENCESPRIV,p.TRIGGERPRIV "
                "FROM SYS.SYSTABLEPERMS p JOIN SYS.SYSTABLES t ON t.TABLEID=p.TABLEID "
                "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID WHERE s.SCHEMANAME="+schema+" AND t.TABLENAME="+name+
                " ORDER BY p.GRANTEE,p.GRANTOR";
        if (task.action==A::GrantPrivileges) {
            validName(task.grantee,k);
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","TRIGGER"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                [&](const auto& privilege){return !allowed.contains(privilege);}))
                fail("请选择 Derby 表权限。");
            const auto recipient=task.grantee=="PUBLIC"?QString("PUBLIC"):quoteIdentifier(task.grantee,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke?" FROM ":" TO ")+recipient;
        }
    }
    if (k==K::HsqlDb) {
        if (task.node.schema.isEmpty() || (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)))
            fail("请选择带 Schema 的 HyperSQL 用户表。");
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请选择不同的目标表名。");
            auto destination=task.node;
            destination.object=task.targetName;
            return "CREATE TABLE "+tableQualifiedName(p,destination)+" AS (SELECT * FROM "+table+")"+
                (task.action==A::CopyStructure?" WITH NO DATA":" WITH DATA");
        }
        if (task.action==A::Drop) return "DROP TABLE "+table+(task.cascade ? " CASCADE" : " RESTRICT");
        if (task.action==A::Truncate) return "TRUNCATE TABLE "+table+" CONTINUE IDENTITY";
        if (task.action==A::TablePrivileges)
            return "SELECT GRANTOR,GRANTEE,PRIVILEGE_TYPE,IS_GRANTABLE FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE TABLE_SCHEMA="+
                literal(task.node.schema,k)+" AND TABLE_NAME="+literal(task.node.object,k)+" ORDER BY GRANTEE,PRIVILEGE_TYPE,GRANTOR";
        if (task.action==A::GrantPrivileges) {
            validName(task.grantee,k);
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                [&](const auto& privilege){return !allowed.contains(privilege);}))
                fail("请选择 HyperSQL 表权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke?" FROM ":" TO ")+quoteIdentifier(task.grantee,k)+(task.revoke?" RESTRICT":"");
        }
    }
    if (isH2Family(k)) {
        if (task.node.schema.isEmpty() || (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)))
            fail("请选择带 Schema 的 H2 用户表。");
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请选择不同的目标表名。");
            auto destination=task.node;
            destination.object=task.targetName;
            return "CREATE TABLE "+tableQualifiedName(p,destination)+" AS SELECT * FROM "+table+
                (task.action==A::CopyStructure?" WITH NO DATA":" WITH DATA");
        }
        if (task.action==A::Analyze) return "ANALYZE TABLE "+table;
        if (task.action==A::Drop) return "DROP TABLE "+table+(task.cascade?" CASCADE":" RESTRICT");
        if (task.action==A::TablePrivileges)
            return "SELECT GRANTEE,PRIVILEGE_TYPE,IS_GRANTABLE FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE TABLE_SCHEMA="+
                literal(task.node.schema,k)+" AND TABLE_NAME="+literal(task.node.object,k)+" ORDER BY GRANTEE,PRIVILEGE_TYPE";
        if (task.action==A::GrantPrivileges) {
            validName(task.grantee,k);
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                [&](const auto& privilege){return !allowed.contains(privilege);}))
                fail("请选择 H2 表权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+quoteIdentifier(task.grantee,k);
        }
    }
    if (k==K::Dremio) {
        if (task.node.schema.isEmpty() || task.cascade || (tableActionWrites(task.action) &&
            (p.http.enabled || isSystemCatalogNode(k,task.node))))
            fail("请选择可操作的 Dremio 用户表。");
        if (task.action==A::Truncate || task.action==A::DeleteRows) return "TRUNCATE TABLE "+table;
        if (task.action==A::Drop) return "DROP TABLE "+table;
        if (task.action==A::Optimize) return "OPTIMIZE TABLE "+table;
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请选择不同的目标表名。");
            auto target=task.node;
            target.object=task.targetName;
            return "CREATE TABLE "+dremioObjectName(target)+" AS SELECT * FROM "+table+
                (task.action==A::CopyStructure ? " LIMIT 0" : "");
        }
        if (task.action==A::TablePrivileges)
            return "SELECT grantee_id,grantee_type,privilege,object_id FROM sys.privileges WHERE object_type='PDS'";
        if (task.action==A::GrantPrivileges) {
            if (task.grantee.isEmpty() || task.grantee.contains(QChar::Null)) fail("请输入要授权的用户。");
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE","ALTER","TRUNCATE","DROP"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                [&](const auto& privilege){return !allowed.contains(privilege);}))
                fail("请选择 Dremio 表权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke?" FROM USER ":" TO USER ")+quoteIdentifier(task.grantee,k);
        }
    }
    if (isTrinoFamily(k)) {
        if (task.node.database.isEmpty() || task.node.schema.isEmpty() || task.cascade ||
            (tableActionWrites(task.action) && (p.http.enabled || isSystemCatalogNode(k,task.node))))
            fail("请选择可操作的 Catalog 用户表。");
        if (task.action==A::Rename || task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            auto target=task.node;
            target.object=task.targetName;
            if (target.object.compare(task.node.object,Qt::CaseInsensitive)==0 || isSystemCatalogNode(k,target))
                fail("请选择不同的用户表名。");
            const auto name=tableQualifiedName(p,target);
            if (task.action==A::Rename) return "ALTER TABLE "+table+" RENAME TO "+name;
            if (task.action==A::CopyStructure) return "CREATE TABLE "+name+" (LIKE "+table+" EXCLUDING PROPERTIES)";
            return "CREATE TABLE "+name+" AS SELECT * FROM "+table;
        }
        if (task.action==A::Analyze) return "ANALYZE "+table;
        if (task.action==A::TablePrivileges) return "SHOW GRANTS ON TABLE "+table;
        if (task.action==A::GrantPrivileges) {
            validName(task.grantee,k);
            const QStringList allowed=k==K::PrestoSql ? QStringList{"SELECT","INSERT","DELETE"} :
                QStringList{"SELECT","INSERT","UPDATE","DELETE"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                [&](const auto& privilege){return !allowed.contains(privilege);}))
                fail("请选择此引擎支持的表权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke?" FROM USER ":" TO USER ")+quoteIdentifier(task.grantee,k);
        }
    }
    if (hasAnalyticalJdbcWorkbench(k)) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统目录仅供查看。");
        if (k==K::GBase8a && task.action==A::TablePrivileges)
            return "SELECT GRANTEE,PRIVILEGE_TYPE,IS_GRANTABLE FROM information_schema.table_privileges WHERE table_schema="+
                olapString(task.node.database)+" AND table_name="+olapString(task.node.object);
        if (k==K::GBase8a && task.action==A::DeleteRows) return "TRUNCATE TABLE "+table;
        if ((k==K::GBase8a || k==K::Exasol) && task.action==A::Rename) {
            validName(task.targetName,k);
            auto target=task.node;
            target.object=task.targetName;
            return "RENAME TABLE "+table+" TO "+(k==K::GBase8a?tableQualifiedName(p,target):quoteIdentifier(task.targetName,k));
        }
        if (k==K::Teradata && task.action==A::Rename) {
            validName(task.targetName,k);
            auto target=task.node;
            target.object=task.targetName;
            return "RENAME TABLE "+table+" TO "+tableQualifiedName(p,target);
        }
        if (task.action==A::Analyze && k==K::Phoenix) return "UPDATE STATISTICS "+table;
        if (k==K::Phoenix && task.action==A::TablePrivileges)
            return "-- 通过 Phoenix JDBC 读取 HBase 表级权限";
        if (k==K::Phoenix && task.action==A::GrantPrivileges) {
            const QHash<QString,QChar> native{{"READ",'R'},{"WRITE",'W'},{"EXEC",'X'},{"CREATE",'C'},{"ADMIN",'A'}};
            QString actions;
            for (const auto& privilege:task.privileges) {
                if (!native.contains(privilege)) fail("请选择 Phoenix HBase 访问权限。");
                if (!actions.contains(native.value(privilege))) actions+=native.value(privilege);
            }
            if (actions.isEmpty()) fail("请选择至少一项 HBase 权限。");
            const bool group=task.grantee.startsWith('@');
            const auto name=group?task.grantee.mid(1).trimmed():task.grantee.trimmed();
            validName(name,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+phoenixLiteral(actions)+" ON TABLE "+table+
                (task.revoke?" FROM ":" TO ")+(group?"GROUP ":"")+phoenixLiteral(name);
        }
        if (task.action==A::Analyze && k==K::GBase8a) return "ANALYZE TABLE "+table;
        if (task.action==A::Optimize && k==K::Exasol) return "REORGANIZE TABLE "+table;
        if (task.action==A::Analyze && k==K::Teradata) {
            if (task.dimension.isEmpty()) return "COLLECT STATISTICS ON "+table;
            validName(task.dimension,k);
            return "COLLECT STATISTICS COLUMN ("+quoteIdentifier(task.dimension,k)+") ON "+table;
        }
        if (task.action==A::Analyze && k==K::Vertica) return "SELECT ANALYZE_STATISTICS("+literal(table,k)+")";
        if (task.action==A::TablePrivileges && k==K::Exasol)
            return "SELECT grantee,privilege,grantor,owner FROM EXA_ALL_OBJ_PRIVS WHERE object_schema="+
                literal(task.node.schema,k)+" AND object_name="+literal(task.node.object,k)+" AND object_type='TABLE' "
                "ORDER BY grantee,privilege";
        if (task.action==A::TablePrivileges && k==K::Teradata)
            return "SELECT UserName AS Grantee,'USER' AS PrincipalType,AccessRight,GrantAuthority,GrantorName,ColumnName "
                "FROM DBC.AllRightsVX WHERE DatabaseName="+literal(task.node.database,k)+" AND TableName="+
                literal(task.node.object,k)+" UNION ALL SELECT RoleName,'ROLE',AccessRight,'N',GrantorName,ColumnName "
                "FROM DBC.AllRoleRightsV WHERE DatabaseName="+literal(task.node.database,k)+" AND TableName="+
                literal(task.node.object,k)+" ORDER BY 1,2,3,6";
        if (task.action==A::TablePrivileges && k==K::Vertica)
            return "SELECT grantee,privileges_description,grantor FROM v_catalog.grants WHERE object_schema="+
                literal(task.node.schema,k)+" AND object_name="+literal(task.node.object,k)+" AND object_type='TABLE'";
        if (task.action==A::GrantPrivileges && k==K::GBase8a) {
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE","ALTER"};
            if (task.privileges.isEmpty()) fail("请选择表权限。");
            for (const auto& privilege:task.privileges)
                if (!allowed.contains(privilege)) fail("GBase 8a 不支持所选的表权限。");
            validName(task.grantee,k);
            const auto host=task.granteeHost.isEmpty()?QString("%"):task.granteeHost;
            validName(host,k);
            const auto principal=quoteIdentifier(task.grantee,k)+"@"+quoteIdentifier(host,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+principal;
        }
        if (task.action==A::GrantPrivileges && (k==K::Vertica || k==K::Teradata || k==K::Exasol)) {
            const auto allowed=k==K::Exasol ? QStringList{"SELECT","INSERT","UPDATE","DELETE","ALTER"} :
                QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
            if (task.privileges.isEmpty()) fail("请选择表权限。");
            for (const auto& privilege:task.privileges)
                if (!allowed.contains(privilege)) fail("此连接不支持所选权限。");
            validName(task.grantee,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+quoteIdentifier(task.grantee,k);
        }
        if (task.action==A::CopyData || task.action==A::CopyStructure) {
            validName(task.targetName,k);
            if (task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请输入与原表不同的名称。");
            auto target=task.node;
            target.object=task.targetName;
            const auto name=tableQualifiedName(p,target);
            if (k==K::Phoenix) return "-- 读取源表和索引的 Phoenix 原生建表语句以复制到 "+name;
            if (k==K::GBase8a) return "CREATE TABLE "+name+" LIKE "+table;
            if (k==K::Exasol) return "CREATE TABLE "+name+" (LIKE "+table+" INCLUDING DEFAULTS INCLUDING COMMENTS)";
            if (k==K::Teradata) return "CREATE TABLE "+name+" AS "+table+(task.action==A::CopyData?" WITH DATA":" WITH NO DATA");
            return "CREATE TABLE "+name+" LIKE "+table+" INCLUDING PROJECTIONS";
        }
    }
    if (k==K::CnosDb) {
        if (tableActionWrites(task.action) && (isSystemCatalogNode(k,task.node) || p.http.enabled ||
            (task.node.detail!="TSKV" && !task.node.detail.isEmpty())))
            fail("请选择 CnosDB 普通时序表");
        if (task.action==A::Drop) return "DROP TABLE "+table;
        if (task.action==A::DeleteRows) return "DELETE FROM "+table;
        if (task.action==A::CountRows) return "SELECT COUNT(*) FROM "+table;
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            auto target=task.node;
            target.object=task.targetName;
            if (target.object.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请输入 CnosDB 新表名");
            return "-- 读取原生目录后复制到 "+cnosDbName(target);
        }
        return {};
    }
    if (k==K::IoTDb) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统对象仅供查看");
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            if (!p.iotdbTable || task.cascade) fail("复制需要 IoTDB 表模型");
            validName(task.targetName,k);
            auto target=task.node;
            target.object=task.targetName;
            if (target.object.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请输入 IoTDB 新表名");
            return "-- 读取原生表定义并复制到 "+iotdbObjectName(p,target);
        }
        if (task.action==A::Rename && p.iotdbTable) {
            validName(task.targetName,k);
            return "ALTER TABLE "+table+" RENAME TO "+quoteIdentifier(task.targetName,k);
        }
        if (task.action==A::Drop && p.iotdbTable) return "DROP TABLE "+table;
        if (task.action==A::DeleteRows) return "DELETE FROM "+table+(p.iotdbTable?"":".*");
        if (task.action==A::CountRows) return "SELECT COUNT(*) FROM "+table;
        if (task.action==A::Rename || task.action==A::Drop) fail("请选择 IoTDB 表模型中的表");
        return {};
    }
    if (k==K::Tdengine) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统对象仅供查看");
        const auto type=task.node.tableProperties.value("tdengineTableKind").toString();
        if (task.action==A::CopyStructure || task.action==A::CopyData) {
            auto target=task.node;
            target.object=task.targetName;
            if (task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请选择不同的 TDengine 表名");
            return "-- 读取源表定义后复制到 " + tdengineName(target);
        }
        if (task.action==A::Drop)
            return QString(type=="SUPER_TABLE"?"DROP STABLE ":"DROP TABLE ")+table;
        if (task.action==A::DeleteRows) return "DELETE FROM "+table;
        if (task.action==A::CountRows) return "SELECT COUNT(*) FROM "+table;
        if (task.action==A::TablePrivileges) return
            "SELECT user_name, priv_type, priv_scope, condition FROM information_schema.ins_user_privileges WHERE db_name = "+
            tdengineLiteral(task.node.database)+" AND table_name = "+tdengineLiteral(task.node.object);
        if (task.action==A::GrantPrivileges) {
            const QSet<QString> allowed{"READ","WRITE","ALTER","ALL"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                [&](const auto& privilege) { return !allowed.contains(privilege); }))
                fail("请选择 TDengine 表权限");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+tdengineIdentifier(task.grantee);
        }
        return {};
    }
    if (k==K::QuestDb) {
        if (p.http.enabled || task.cascade) fail("QuestDB 表工具需要直接操作普通表");
        if (task.action==A::Rename || task.action==A::CopyStructure || task.action==A::CopyData) {
            validName(task.targetName,k);
            if (task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请输入不同的表名");
            auto target = task.node;
            target.object = task.targetName;
            const auto name = questDbName(target);
            if (task.action==A::Rename) return "RENAME TABLE " + table + " TO " + name;
            return "CREATE TABLE " + name + " (LIKE " + table + ')' +
                (task.action==A::CopyData ? ";\nINSERT INTO " + name + " SELECT * FROM " + table : QString{});
        }
        if (task.action==A::DeleteRows || task.action==A::Truncate) return "TRUNCATE TABLE " + table;
        if (task.action==A::Drop) return "DROP TABLE " + table;
        if (task.action==A::Optimize) return "VACUUM TABLE " + table;
        if (task.action==A::CountRows) return "SELECT count() FROM " + table;
        if (task.action==A::TablePrivileges)
            return "SELECT * FROM active_grants() WHERE table_name = " + literal(task.node.object,k);
        if (task.action==A::GrantPrivileges) {
            validName(task.grantee,k);
            const QSet<QString> allowed{"SELECT","INSERT","UPDATE","TRUNCATE TABLE","DROP TABLE",
                                        "ADD COLUMN","DROP COLUMN","VACUUM TABLE"};
            if (task.privileges.isEmpty() || std::any_of(task.privileges.cbegin(),task.privileges.cend(),
                    [&](const auto& privilege) { return !allowed.contains(privilege); }))
                fail("请选择 QuestDB Enterprise 表权限");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+quoteIdentifier(task.grantee,k);
        }
    }
    if (k==K::DuckDb) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统表仅供查看。");
        if (task.action==A::Analyze) return "ANALYZE";
    }
    if (hasOlapWorkbench(k)) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统表仅供查看。");
        switch (task.action) {
        case A::Rename:
            validName(task.targetName,k);
            if (task.targetName==task.node.object) fail("请输入不同的表名。");
            return "ALTER TABLE "+table+" RENAME "+quoteIdentifier(task.targetName,k);
        case A::Drop:
            if (task.cascade) fail("此引擎使用普通 DROP TABLE。");
            return "DROP TABLE "+table;
        case A::Truncate: case A::DeleteRows: return "TRUNCATE TABLE "+table;
        case A::Analyze: return "ANALYZE TABLE "+table;
        case A::TablePrivileges:
            return "SELECT GRANTEE,PRIVILEGE_TYPE,IS_GRANTABLE FROM information_schema.table_privileges WHERE "
                "TABLE_SCHEMA="+olapString(task.node.database)+" AND TABLE_NAME="+olapString(task.node.object);
        case A::GrantPrivileges: {
            const QStringList allowed=k==K::StarRocks?QStringList{"SELECT","INSERT","UPDATE","DELETE","ALTER","DROP"}:
                QStringList{"SELECT_PRIV","LOAD_PRIV","ALTER_PRIV","DROP_PRIV"};
            if (task.privileges.isEmpty()) fail("请选择要变更的表权限。");
            for (const auto& privilege:task.privileges)
                if (!allowed.contains(privilege)) fail("该引擎不支持所选权限。");
            validName(task.grantee,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+
                (k==K::StarRocks?"TABLE ":"")+table+(task.revoke?" FROM ROLE ":" TO ROLE ")+quoteIdentifier(task.grantee,k);
        }
        default: break;
        }
    }
    if (k==K::Databend) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node)) fail("系统表仅供查看。");
        switch (task.action) {
        case A::Rename: {
            auto target=task.node;
            target.object=task.targetName;
            validName(target.object,k);
            if (target.object==task.node.object) fail("请输入不同的表名。");
            return "RENAME TABLE "+table+" TO "+tableQualifiedName(p,target);
        }
        case A::Drop:
            if (task.cascade) fail("Databend 表使用原生 DROP TABLE。");
            return "DROP TABLE "+table;
        case A::Truncate: case A::DeleteRows: return "TRUNCATE TABLE "+table;
        case A::Optimize: return "OPTIMIZE TABLE "+table+" COMPACT";
        case A::TablePrivileges: return "SHOW GRANTS ON TABLE "+table;
        case A::GrantPrivileges: {
            const QStringList allowed{"SELECT","INSERT"};
            if (task.privileges.isEmpty()) fail("请至少选择一项 Databend 表权限。");
            for (const auto& privilege:task.privileges)
                if (!allowed.contains(privilege)) fail("此对象不支持所选权限。");
            validName(task.grantee,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ROLE ":" TO ROLE ")+databendString(task.grantee);
        }
        default: break;
        }
    }
    if (k==K::ClickHouse) {
        if (tableActionWrites(task.action) && isSystemCatalogNode(k,task.node))
            fail("系统表仅供查看。");
        switch (task.action) {
        case A::Rename: {
            auto target=task.node;
            target.object=task.targetName;
            validName(target.object,k);
            if (target.object==task.node.object) fail("请输入不同的目标表名。");
            return "RENAME TABLE "+table+" TO "+tableQualifiedName(p,target);
        }
        case A::Drop:
            if (task.cascade) fail("ClickHouse 表使用原生 DROP TABLE。");
            return "DROP TABLE "+table+" SYNC";
        case A::Truncate: case A::DeleteRows: return "TRUNCATE TABLE "+table+" SYNC";
        case A::Check: return "CHECK TABLE "+table;
        case A::Optimize: return "OPTIMIZE TABLE "+table;
        case A::TablePrivileges: {
            const auto text=[](const QString& value) { return "unhex('"+QString::fromLatin1(value.toUtf8().toHex())+"')"; };
            const auto database=task.node.database.isEmpty()?p.database:task.node.database;
            const auto scope=database.isEmpty()?QString("currentDatabase()"):text(database);
            return "SELECT user_name, role_name, toString(access_type) AS privilege, database, table, column, is_partial_revoke, grant_option "
                "FROM system.grants WHERE (database IS NULL OR database="+scope+") AND (table IS NULL OR table="+text(task.node.object)+
                ") ORDER BY user_name, role_name, access_type";
        }
        case A::GrantPrivileges: {
            const QStringList allowed{"SELECT","INSERT","ALTER UPDATE","ALTER DELETE","ALTER TABLE","DROP TABLE","TRUNCATE","OPTIMIZE"};
            if (task.privileges.isEmpty()) fail("请选择 ClickHouse 表权限。");
            for (const auto& privilege:task.privileges)
                if (!allowed.contains(privilege)) fail("此表不支持所选权限。");
            validName(task.grantee,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+quoteIdentifier(task.grantee,k);
        }
        default: break;
        }
    }
    if (k==K::Access) {
        if (task.cascade) fail("UCanAccess 不支持持久化级联删除表。");
        if (tableActionWrites(task.action) && accessSystemName(task.node.object)) fail("系统表仅供查看。");
        switch (task.action) {
        case A::Rename:
            if (task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0) fail("新表名必须不同。");
            return "ALTER TABLE "+table+" RENAME TO "+accessIdentifier(task.targetName);
        case A::CopyData: case A::CopyStructure:
            if (task.targetName.compare(task.node.object,Qt::CaseInsensitive)==0 || accessSystemName(task.targetName))
                fail("请选择不同的 Access 本地表名。");
            return "CREATE TABLE "+accessIdentifier(task.targetName)+" AS (SELECT * FROM "+table+")"+
                (task.action==A::CopyData ? " WITH DATA" : " WITH NO DATA");
        case A::Check: return "SELECT COUNT(*) AS row_count FROM "+table;
        default: break;
        }
    }
    if (k==K::ManticoreSearch) {
        if (task.cascade) fail("Manticore 删除表使用原生 DROP TABLE。");
        if (tableActionWrites(task.action) && task.node.object.startsWith("system.")) fail("系统搜索表仅供查看。");
        switch (task.action) {
        case A::Rename:
            return "ALTER TABLE "+table+" RENAME "+manticoreName(manticoreCreatedName(task.targetName));
        case A::CopyStructure: case A::CopyData:
            return "CREATE TABLE "+manticoreName(manticoreCreatedName(task.targetName))+" LIKE "+table+(task.action==A::CopyData ? " WITH DATA" : "");
        case A::DeleteRows: case A::Truncate: return "TRUNCATE TABLE "+table;
        case A::Check: return "SHOW TABLE "+table+" STATUS";
        case A::Optimize: return "OPTIMIZE TABLE "+table;
        case A::GrantPrivileges: {
            if (task.privileges.size()!=1 || task.grantee.trimmed().isEmpty()) fail("请输入用户和一项 Manticore 权限。");
            const auto permission=task.privileges.front().toLower();
            if (!QStringList{"read","write","schema"}.contains(permission)) fail("搜索表权限为 read、write 或 schema。");
            return QString(task.revoke ? "REVOKE " : "GRANT ")+permission+" ON "+manticoreText(task.node.object)+
                (task.revoke ? " FROM " : " TO ")+manticoreText(task.grantee);
        }
        case A::TablePrivileges: return "SHOW PERMISSIONS";
        default: break;
        }
    }
    if (k==K::SapHana) {
        switch (task.action) {
        case A::Rename: {
            auto target=task.node;
            target.object=task.targetName;
            validName(target.object,k);
            if (target.object==task.node.object) fail("请输入与原表不同的名称。");
            return "RENAME TABLE "+table+" TO "+tableQualifiedName(p,target);
        }
        case A::Drop: return "DROP TABLE "+table+(task.cascade?" CASCADE":" RESTRICT");
        case A::Check:
            return "SELECT TABLE_TYPE,IS_TEMPORARY,TABLE_OID FROM SYS.TABLES WHERE SCHEMA_NAME="+
                literal(task.node.schema,k)+" AND TABLE_NAME="+literal(task.node.object,k);
        case A::TablePrivileges:
            return "SELECT GRANTEE,PRIVILEGE,IS_GRANTABLE FROM SYS.GRANTED_PRIVILEGES WHERE SCHEMA_NAME="+
                literal(task.node.schema,k)+" AND OBJECT_NAME="+literal(task.node.object,k);
        case A::GrantPrivileges: {
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","DROP"};
            if (task.privileges.isEmpty()) fail("请至少选择一项 SAP HANA 表权限。");
            for (const auto& privilege : task.privileges)
                if (!allowed.contains(privilege)) fail("此 SAP HANA 表不支持所选权限。");
            validName(task.grantee,k);
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON "+table+
                (task.revoke?" FROM ":" TO ")+quoteIdentifier(task.grantee,k);
        }
        default: break;
        }
    }
    if (isSpanner(k)) {
        const auto value=[&](const QString& text) { return k==K::SpannerPostgres ?
            literal(text,k) : bigQueryString(text); };
        switch (task.action) {
        case A::Rename: {
            auto target=task.node;
            target.object=task.targetName;
            if (target.object.compare(task.node.object,Qt::CaseInsensitive)==0) fail("请输入不同的 Spanner 表名。");
            if (k==K::SpannerPostgres) {
                target.schema.clear();
                return "ALTER TABLE "+table+" RENAME TO "+spannerObjectName(p,target);
            }
            return "RENAME TABLE "+table+" TO "+spannerObjectName(p,target);
        }
        case A::DeleteRows: return "DELETE FROM "+table+" WHERE TRUE";
        case A::Check:
            return "SELECT TABLE_TYPE,SPANNER_STATE FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA="+
                value(task.node.schema)+" AND TABLE_NAME="+value(task.node.object);
        case A::GrantPrivileges: {
            const QStringList allowed{"SELECT","INSERT","UPDATE","DELETE"};
            auto role=task.node;
            role.schema.clear();
            role.object=task.grantee;
            if (task.privileges.isEmpty()) fail("请至少选择一项 Spanner 表权限。");
            for (const auto& privilege : task.privileges)
                if (!allowed.contains(privilege)) fail("此 Spanner 表不支持所选权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (k==K::SpannerPostgres ? (task.revoke ? " FROM " : " TO ") :
                    (task.revoke ? " FROM ROLE " : " TO ROLE "))+spannerObjectName(p,role);
        }
        case A::TablePrivileges:
            return "SELECT GRANTEE,PRIVILEGE_TYPE FROM INFORMATION_SCHEMA.TABLE_PRIVILEGES WHERE TABLE_SCHEMA="+
                value(task.node.schema)+" AND TABLE_NAME="+value(task.node.object);
        default: break;
        }
    }
    if (k==K::BigQuery) {
        switch (task.action) {
        case A::DeleteRows: return "DELETE FROM "+table+" WHERE TRUE";
        case A::Rename:
            if (task.targetName.contains('.') || task.targetName.contains('*') || task.targetName==task.node.object)
                fail("请输入另一个 BigQuery 表名。");
            return "ALTER TABLE "+table+" RENAME TO "+bigQueryIdentifier(task.targetName);
        case A::CopyStructure: case A::CopyData: {
            auto target=task.node;
            target.object=task.targetName;
            return "CREATE TABLE "+bigQueryRelationName(p,target)+(task.action==A::CopyStructure ? " LIKE " : " COPY ")+table;
        }
        case A::Check: return "SELECT COUNT(*) AS row_count FROM "+table;
        case A::GrantPrivileges: {
            const auto principal=task.grantee.trimmed();
            static const QRegularExpression member(R"(^(?:(?:user|group|serviceAccount):[^\s@]+@[^\s@]+|domain:[A-Za-z0-9.-]+)$)");
            if (!member.match(principal).hasMatch() || principal.size()>320)
                fail("请输入完整的 IAM 主体，例如 user:name@example.com。");
            const QStringList allowed{"roles/bigquery.dataViewer","roles/bigquery.dataEditor","roles/bigquery.dataOwner"};
            QStringList roles;
            for (const auto& role : task.privileges) {
                if (!allowed.contains(role)) fail("请选择适用于该表的 BigQuery IAM 角色。");
                roles<<bigQueryIdentifier(role);
            }
            if (roles.isEmpty()) fail("请至少选择一个 BigQuery IAM 角色。");
            return QString(task.revoke ? "REVOKE " : "GRANT ")+roles.join(", ")+" ON TABLE "+table+
                (task.revoke ? " FROM " : " TO ")+bigQueryString(principal);
        }
        case A::TablePrivileges: case A::ImportCsv: case A::ExportCsv: case A::ExportSql: case A::Dictionary:
            return {};
        default: break;
        }
    }
    switch(task.action) {
    case A::GrantPrivileges:{
        if (k==K::Impala) {
            validName(task.grantee,k);
            static const QSet<QString> allowed{"SELECT","INSERT","REFRESH","ALTER","DROP","ALL"};
            if (task.privileges.size()!=1) fail("请选择一项要变更的 Impala 权限。");
            for (const auto& privilege:task.privileges)
                if (!allowed.contains(privilege)) fail("Impala 表权限类型无效。");
            return QString(task.revoke ? "REVOKE " : "GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke ? " FROM USER " : " TO USER ")+quoteIdentifier(task.grantee,k);
        }
        if (isCqlFamily(k)) {
            if (task.grantee.trimmed().isEmpty() || task.grantee.toUtf8().size()>128 ||
                task.grantee.contains(QChar(0))) fail("请输入 CQL 角色名称。");
            QStringList privileges;
            for (const auto& permission:task.privileges) {
                const auto native=permission=="INSERT" || permission=="UPDATE" || permission=="DELETE" ? QString("MODIFY") : permission;
                if (!QStringList{"SELECT","MODIFY","ALTER","DROP","AUTHORIZE"}.contains(native))
                    fail("CQL 表权限支持 SELECT、MODIFY、ALTER、DROP 和 AUTHORIZE。");
                if (!privileges.contains(native)) privileges << native;
            }
            if (privileges.size()!=1) fail("CQL 每次授权或撤销一项权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+privileges.front()+" ON TABLE "+table+
                (task.revoke?" FROM ":" TO ")+literal(task.grantee,k);
        }
        validName(task.grantee,k);static const QSet<QString> allowed={"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};if(task.privileges.isEmpty())fail("请选择权限");for(auto priv:task.privileges)if(!allowed.contains(priv) || (k==K::PolarDbX && priv=="REFERENCES"))fail("权限类型无效");
        auto principal=mysql(k)?quoteIdentifier(task.grantee,k)+"@"+quoteIdentifier(task.granteeHost,k):quoteIdentifier(task.grantee,k);
        if (k==K::Db2) return QString(task.revoke ? "REVOKE " : "GRANT ")+task.privileges.join(", ") +
            " ON TABLE "+table+(task.revoke ? " FROM USER " : " TO USER ")+principal;
        if (usesHiveFieldDdl(k)) {
            if (task.privileges.contains("REFERENCES")) fail("Hive 表授权不包含 REFERENCES 权限。");
            return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+" ON TABLE "+table+
                (task.revoke?" FROM USER ":" TO USER ")+principal;
        }
        if (k==K::DatabricksSql) {
            QStringList privileges;
            for (const auto& privilege:task.privileges) {
                const auto native=privilege=="INSERT" || privilege=="UPDATE" || privilege=="DELETE" ? QString("MODIFY") : privilege;
                if (!privileges.contains(native)) privileges<<native;
            }
            return QString(task.revoke?"REVOKE ":"GRANT ")+privileges.join(", ")+" ON TABLE "+table+
                (task.revoke?" FROM ":" TO ")+principal;
        }
        return QString(task.revoke?"REVOKE ":"GRANT ")+task.privileges.join(", ")+
            (usesPostgresCompatibleSql(k) || k==K::Snowflake || k==K::KwDb ?" ON TABLE ":" ON ")+table+
            (task.revoke?" FROM ":" TO ")+(k==K::Snowflake ? "ROLE " : "")+principal;
    }
    case A::TablePrivileges:
        if (isCqlFamily(k)) return "LIST ALL PERMISSIONS ON TABLE "+table;
        if (k==K::Db2)
            return "SELECT GRANTEE,GRANTEETYPE,GRANTOR,SELECTAUTH,INSERTAUTH,UPDATEAUTH,DELETEAUTH,"
                "REFAUTH,INDEXAUTH,ALTERAUTH,CONTROLAUTH FROM SYSCAT.TABAUTH WHERE TABSCHEMA="+
                literal(task.node.schema,k)+" AND TABNAME="+literal(task.node.object,k)+" ORDER BY GRANTEE,GRANTOR";
        if (k==K::Impala) return p.user.isEmpty() ? QString{} :
            "SHOW GRANT USER "+quoteIdentifier(p.user,k)+" ON TABLE "+table;
        if (usesHiveFieldDdl(k)) return "SHOW GRANT ON TABLE "+table;
        if(k==K::CockroachDb || k==K::Snowflake || k==K::DatabricksSql)return "SHOW GRANTS ON TABLE " + table;
        if (k==K::KwDb) return "SHOW GRANTS ON TABLE "+table;
        if(usesPostgresCompatibleSql(k))return "SELECT grantee, privilege_type, is_grantable FROM information_schema.role_table_grants WHERE table_schema="+literal(task.node.schema,k)+" AND table_name="+literal(task.node.object,k)+" ORDER BY grantee,privilege_type";
        if(mysql(k))return "SELECT grantee, privilege_type, is_grantable FROM information_schema.table_privileges WHERE table_schema="+literal(task.node.database,k)+" AND table_name="+literal(task.node.object,k)+" ORDER BY grantee,privilege_type";
        if(k==K::SQLServer)return "SELECT USER_NAME(grantee_principal_id) AS grantee,permission_name,state_desc FROM sys.database_permissions WHERE class=1 AND major_id=OBJECT_ID("+literal(table,k)+") ORDER BY grantee,permission_name";
        if (usesSchemaOnlyJdbc(k))
            return "SELECT grantee, privilege, grantable FROM SYS.ALL_TAB_PRIVS WHERE owner=" +
                literal(task.node.schema,k) + " AND table_name=" + literal(task.node.object,k) + " ORDER BY grantee,privilege";
        return "SELECT grantee, privilege, grantable FROM all_tab_privs WHERE table_schema="+literal(task.node.schema,k)+" AND table_name="+literal(task.node.object,k)+" ORDER BY grantee,privilege";
    case A::BuildBI:{validName(task.dimension,k);auto q=quoteIdentifier(task.dimension,k);auto sql=QString(k==K::SQLServer?"SELECT TOP (20) ":"SELECT ")+q+" AS category, COUNT(*) AS value FROM "+table+" GROUP BY "+q+" ORDER BY value DESC";return sql+(typedTableData(k)?" FETCH FIRST 20 ROWS ONLY":k==K::SQLServer?"":" LIMIT 20");}
    case A::GenerateData:case A::ReverseModel:return {};
    case A::Rename:{validName(task.targetName,k);auto target=task.node;target.object=task.targetName;if(mysql(k))return "RENAME TABLE "+table+" TO "+tableQualifiedName(p,target);if(k==K::SQLServer)return "EXEC sp_rename "+literal(table,k)+", "+literal(task.targetName,k)+", 'OBJECT'";return "ALTER TABLE "+table+" RENAME TO "+((k==K::Snowflake || k==K::DatabricksSql || usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) ? tableQualifiedName(p,target) : quoteIdentifier(task.targetName,k));}
    case A::Drop:
        return task.cascade ? catalogObjectChangeSql(p, task.node, CatalogObjectChange::DropCascade)
                            : "DROP TABLE "+table+((isDistributedPostgres(k) || k==K::Snowflake) ? " RESTRICT" : "");
    case A::DeleteRows:return QString(k==K::ArgoDb ? "DELETE FROM TABLE " : "DELETE FROM ")+table+
        (k==K::TdSql || k==K::CockroachDb ? " WHERE 1=1" : "");
    case A::Truncate:
        if (k==K::Db2) return "TRUNCATE TABLE "+table+" RESTRICT WHEN DELETE TRIGGERS IMMEDIATE";
        if(k==K::Doltgres)return "TRUNCATE TABLE "+table;
        return k==K::SQLite?"DELETE FROM "+table:"TRUNCATE TABLE "+table+(isDistributedPostgres(k) ? " RESTRICT" : quesail::usesNativePostgres(k) ? " RESTART IDENTITY" : "");
    case A::CountRows:return QString(k==K::SQLServer?"SELECT COUNT_BIG(*) AS row_count FROM ":"SELECT COUNT(*) AS row_count FROM ")+table+
        (k==K::ScyllaDb ? " BYPASS CACHE" : "");
    case A::Analyze:
        if (k==K::KwDb) {
            if (kwdbTimeSeries(task.node)) fail("KWDB 时序表的统计信息通过服务器维护。");
            return "CREATE STATISTICS quesail_statistics FROM "+table;
        }
        if (k==K::Db2) return "CALL SYSPROC.ADMIN_CMD("+literal("RUNSTATS ON TABLE "+table+" AND INDEXES ALL",k)+")";
        if (k==K::Impala) return "COMPUTE STATS "+table;
        if (k==K::DatabricksSql || usesHiveFieldDdl(k) || usesSparkObjectDialect(k)) return "ANALYZE TABLE "+table+" COMPUTE STATISTICS";
        if (k==K::Snowflake) return "SELECT SYSTEM$CLUSTERING_INFORMATION("+snowflakeLiteral(table)+")";
        if (k==K::CockroachDb) return "ANALYZE " + table;
        if (usesSchemaOnlyJdbc(k))
            return "CALL SYS.DBMS_STATS.GATHER_TABLE_STATS(" + literal(task.node.schema,k) + ", " +
                literal(task.node.object,k) + ")";
        return mysql(k)?"ANALYZE TABLE "+table:k==K::SQLServer?"UPDATE STATISTICS "+table:usesOracleSql(k)?"CALL DBMS_STATS.GATHER_TABLE_STATS("+literal(task.node.schema,k)+", "+literal(task.node.object,k)+")":"ANALYZE "+table;
    case A::Check:case A::Repair:{
        if (k==K::ScyllaDb) return "DESCRIBE TABLE "+table;
        if (k==K::Db2) return "CALL SYSPROC.REORGCHK_TB_STATS('T',"+literal(table,k)+")";
        if (k==K::Impala && task.action==A::Repair) return "ALTER TABLE "+table+" RECOVER PARTITIONS";
        if ((k==K::Hive || usesSparkObjectDialect(k)) && task.action==A::Repair) return "MSCK REPAIR TABLE "+table;
        if (k==K::DatabricksSql && task.action==A::Repair) return "MSCK REPAIR TABLE "+table+" SYNC METADATA";
        static const QSet<QString> options={"","QUICK","FAST","MEDIUM","CHANGED","EXTENDED"};if(!options.contains(task.option))fail("维护选项无效");
        if(k==K::SQLite)return "PRAGMA "+quoteIdentifier(task.node.schema.isEmpty()?"main":task.node.schema,k)+".integrity_check("+literal(task.node.object,k)+")";
        if(k==K::SQLServer)return "DBCC CHECKTABLE ("+literal(table,k)+") WITH NO_INFOMSGS";
        if (k == K::TiDB) {
            if (!task.option.isEmpty()) fail("TiDB 检查表不支持 MySQL 的检查级别选项。");
            return "ADMIN CHECK TABLE " + table;
        }
        return QString(task.action==A::Check?"CHECK TABLE ":"REPAIR TABLE ")+table+(task.option.isEmpty()?QString{}:" "+task.option);
    }
    case A::Optimize:
        if (k==K::Db2) return "CALL SYSPROC.ADMIN_CMD("+literal("REORG TABLE "+table,k)+")";
        if(usesHiveFieldDdl(k))return "ALTER TABLE "+table+" COMPACT 'major'";if(k==K::DatabricksSql || usesSparkObjectDialect(k) || k==K::Impala)return "OPTIMIZE "+table;if(usesPostgresJdbcBindings(k) || usesGaussWireCatalog(k))return "VACUUM ANALYZE "+table;return mysql(k)?"OPTIMIZE TABLE "+table:usesPostgresCompatibleSql(k)?"VACUUM (ANALYZE) "+table:k==K::SQLServer?"ALTER INDEX ALL ON "+table+" REBUILD":"VACUUM";
    case A::CopyData:case A::CopyStructure:
        validName(task.targetName,k);
        if (isCqlFamily(k) && !QRegularExpression(R"(\A[a-zA-Z0-9_]{1,48}\z)").match(task.targetName).hasMatch())
            fail("CQL 表名须为 1 至 48 个英文字母、数字或下划线。");
        if(task.targetName==task.node.object)fail("目标表名必须不同于原表");
        return {};
    default:return {};
    }
}
TableTaskResult runTableTask(const ConnectionProfile& p,const TableTask& task,const Cancellation& cancel,
                             const GenerationProgress& progress, const TaskProgressCallback& backgroundProgress) {
    TableTaskResult out;std::unique_ptr<Database> db;bool transaction=false,created=false,committing=false,irreversibleStarted=false;CatalogNode destination=task.node;destination.object=destination.name=task.targetName;
    QString destinationIdentity;
    QStringList maintainedShards;
    const auto a=task.action;
    try {
        auto sql=tableTaskSql(p,task);
        if (cancel->load()) fail("操作已停止");
        if (isGenericJdbc(p.driver)) return runGenericJdbcTableTask(p,task,cancel,backgroundProgress);
        if (a==A::ExportSql && p.driver==K::CnosDb) {
            const auto error=exportCnosDbSql(p,task.node,task.path,{cancel,backgroundProgress},task.withData);
            if (!error.isEmpty()) fail(error);
            out.applied=true;
            out.report="已保存 CnosDB SQL 脚本。";
            return out;
        }
        if (a==A::ExportSql && p.driver==K::IoTDb) {
            const auto error=exportIoTDbSql(p,task.node,task.path,{cancel,backgroundProgress},task.withData);
            if (!error.isEmpty()) fail(error);
            out.applied=true;
            out.report="已保存 IoTDB SQL 脚本。";
            return out;
        }
        if (a==A::ExportSql && p.driver==K::Tdengine) {
            const auto message=exportTdengineSql(p,task.node,task.path,{cancel,backgroundProgress},task.withData);
            if (!message.isEmpty()) fail(message);
            out.applied=true;
            out.report="已保存 TDengine SQL 脚本。";
            return out;
        }
        if (a == A::ExportSql && p.driver == K::TimescaleDb) {
            const auto message=exportTimescaleSql(p,task.node,task.path,{cancel,backgroundProgress},task.withData);
            if (!message.isEmpty()) fail(message);
            out.applied=true;
            out.report="已保存 TimescaleDB 表 SQL 脚本。";
            return out;
        }
        if (a == A::ExportSql && p.driver == K::CockroachDb) {
            const auto error=exportCockroachSchemaSql(p,task.node,task.path,{cancel,backgroundProgress},task.withData);
            if (!error.isEmpty()) fail(error);
            out.applied=true;
            out.report="已保存 CockroachDB 表 SQL 脚本。";
            return out;
        }
        if (a==A::ExportSql && (p.driver==K::YugabyteDb || p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) ||
            usesPostgresCoordinator(p.driver) || usesPostgresJdbcBindings(p.driver) || p.driver==K::Doltgres)) {
            const auto error=exportPgwireSql(p,task.node,task.path,{cancel,backgroundProgress},task.withData);
            if (!error.isEmpty()) fail(error);
            out.applied=true;
            out.report="已使用原生导出客户端保存表 SQL 脚本。";
            return out;
        }
        if (a == A::ExportSql && quesail::usesNativePostgres(p.driver)) return postgresDump(p,task,cancel,backgroundProgress);
        auto connection = (isTrinoFamily(p.driver) || p.driver==K::Db2 || p.driver==K::CnosDb || p.driver==K::KwDb || isStreamingSql(p.driver) || isInterSystems(p.driver)) ? scopeDatabase(p,task.node) : p;
        if (usesInformixObjectCatalog(p.driver)) connection=informixObjectProfile(p,task.node);
        if (p.driver==K::CnosDb || p.driver==K::KwDb || isStreamingSql(p.driver) || isInterSystems(p.driver)) connection.advanced.initialSql.clear();
        if (hasAnalyticalJdbcWorkbench(p.driver) || isSpanner(p.driver) || p.driver==K::SapHana || p.driver==K::ClickHouse || p.driver==K::Databend || hasOlapWorkbench(p.driver)) connection.advanced.initialSql.clear();
        if (p.driver==K::BigQuery) {
            connection=scopeDatabase(p,task.node);
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::Access) {
            connection.advanced.initialSql.clear();
            if (!tableActionWrites(a) || (a==A::GenerateData && task.generation.preview)) connection.readOnly=true;
        }
        if (p.driver==K::ManticoreSearch) {
            connection.database.clear();
            connection.advanced.initialSql.clear();
        }
        if (isTrinoFamily(p.driver) || p.driver==K::Db2 || isH2Family(p.driver) || p.driver==K::HsqlDb || p.driver==K::Derby) connection.advanced.initialSql.clear();
        if (p.driver==K::Snowflake || p.driver==K::DatabricksSql) {
            connection.database=task.node.database;
            connection.advanced.initialSql.clear();
        }
        if (usesHiveFieldDdl(p.driver)) {
            if (task.node.schema.isEmpty()) fail("请选择 Hive Schema 下的具体表。");
            connection.database=task.node.schema;
            connection.advanced.initialSql.clear();
        }
        const bool spark=usesSparkObjectDialect(p.driver);
        const bool impala=p.driver==K::Impala;
        const bool transwarp=usesTranswarpWarehouse(p.driver);
        const bool warehouse=spark || impala || usesHiveFieldDdl(p.driver);
        if (impala) {
            connection.database=task.node.database;
            connection.advanced.initialSql.clear();
        }
        if (spark) {
            connection=scopeSparkCatalog(std::move(connection),task.node.database);
            connection.advanced.initialSql.clear();
        }
        // Generation opens an isolated session. Profile startup SQL must not
        // run outside its transaction or introduce writes while estimating.
        const bool csv = a == A::ImportCsv || a == A::ExportCsv || a == A::Dictionary;
        if (p.driver==K::Firebird && (a==A::ExportCsv || a==A::ExportSql)) {
            connection.readOnly=true;
            connection.firebirdSnapshotReads=true;
            connection.advanced.initialSql.clear();
        }
        if (usesGaussCatalog(p.driver) || usesPostgresCoordinator(p.driver) || p.driver==K::Doltgres) {
            connection=scopeDatabase(p,task.node);
            connection.advanced.initialSql.clear();
        }
        const bool cql = isCqlFamily(p.driver);
        const bool tiDb = p.driver == K::TiDB;
        const bool exactMySqlFiles = typedMySqlTableFiles(p.driver);
        const bool guardedCopy = p.driver==K::Phoenix || verifiesCopyIdentity(p.driver);
        const bool damengCascade = p.driver == K::Dameng && a == A::Drop && task.cascade;
        if (a == A::GenerateData || damengCascade || (csv && (nativeCsv(p.driver) || cql || typedTableData(p.driver) || exactMySqlFiles || p.driver == K::SQLServer)) ||
            (exactMySqlFiles && (a == A::CopyData || a == A::CopyStructure || a == A::ExportSql)) ||
            (a == A::ExportSql && typedTableData(p.driver)) ||
            (p.driver == K::Dameng && a == A::Analyze)) connection.advanced.initialSql.clear();
        const bool sqlServerTransfer = p.driver == K::SQLServer && (a == A::CopyData || a == A::CopyStructure || a == A::ExportSql);
        if (p.driver == K::SQLServer && (csv || sqlServerTransfer) && !task.node.database.isEmpty())
            connection.database = task.node.database;
        if (sqlServerTransfer) connection.advanced.initialSql.clear();
        if (p.driver == K::PolarDbX && (a == A::CopyStructure || a == A::CopyData))
            connection.database = task.node.database;
        if (p.driver == K::Dolt || p.driver == K::TdSql || p.driver == K::GoldenDb || (p.driver==K::PolarDbPostgres || p.driver==K::IvorySql) ||
            p.driver == K::TimescaleDb || isDistributedPostgres(p.driver)) {
            if (!task.node.database.isEmpty()) connection.database = task.node.database;
            connection.advanced.initialSql.clear();
        }
        if (cql) {
            connection.readOnly = false;
            connection.database = task.node.schema;
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::SQLServer && a==A::Drop && task.cascade) {
            connection.advanced.initialSql.clear();
            if (!task.node.database.isEmpty()) connection.database=task.node.database;
            db=connectDatabase(connection);
            executeSqlServerCascade(*db,connection,task.node,cancel);
            out.applied=true;
            return out;
        }
        if (p.driver==K::Ignite3 || p.driver==K::Ignite2) connection.advanced.initialSql.clear();
        db = connectDatabase(connection);
        if (p.driver==K::Ignite3) {
            if (a==A::ExportSql) return exportIgnite3Table(*db,task,{cancel,backgroundProgress});
            if (a==A::CopyStructure || a==A::CopyData)
                return copyIgnite3Table(*db,task,{cancel,backgroundProgress});
        }
        if (p.driver==K::Ignite2) {
            if (a==A::ExportSql) return exportIgnite2Table(*db,task,{cancel,backgroundProgress});
            if (a==A::CopyStructure || a==A::CopyData)
                return copyIgnite2Table(*db,task,{cancel,backgroundProgress});
        }
        QString igniteIdentity;
        if (p.driver==K::Ignite3 && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            igniteIdentity=ignite3TableId(*db,task.node,cancel);
            if (igniteIdentity.isEmpty() || (!task.node.key.isEmpty() && task.node.key!=igniteIdentity))
                fail("Ignite 3 目标表身份已变化，请刷新目录。");
        }
        if (p.driver==K::Ignite2 && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            igniteIdentity=ignite2TableIdentity(*db,task.node,cancel);
            if (igniteIdentity.isEmpty() || (!task.node.key.isEmpty() && task.node.key!=igniteIdentity))
                fail("Ignite 2 表与缓存身份已经变化。");
            if ((a==A::ImportCsv || a==A::GenerateData || a==A::DeleteRows) &&
                !ignite2TransactionalTable(*db,task.node,cancel))
                fail("Ignite 2 批量写入需要 Calcite 和启用 SQL 事务的 TRANSACTIONAL 缓存。");
        }
        QString derbyIdentity;
        if (p.driver==K::Derby && tableActionWrites(a)) {
            derbyIdentity=derbyTableId(*db,task.node,cancel);
            if (derbyIdentity.isEmpty() || (!task.node.key.isEmpty() && task.node.key!=derbyIdentity))
                fail("请选择身份已确认的 Derby 用户基表。");
        }
        if (p.driver==K::HsqlDb) {
            if (tableActionWrites(a) && !hsqlWritableBaseTable(*db,task.node,cancel))
                fail("请选择 HyperSQL 本地持久的 MEMORY 或 CACHED 普通表。");
            if (a==A::CopyStructure || a==A::CopyData) {
                const auto result=db->execute(sql,{},cancel);
                out.cancelled=result.cancelled;
                out.error=result.error;
                out.rows=result.affectedRows;
                out.commitUnknown=result.executionUnknown || result.cancelled;
                out.applied=out.error.isEmpty() && !out.cancelled && !out.commitUnknown;
                if (out.applied) out.report="已复制表的列。请按目标表用途配置约束、索引和触发器。";
                return out;
            }
        }
        if (isH2Family(p.driver)) {
            if (tableActionWrites(a) && !h2WritableBaseTable(*db,task.node,cancel))
                fail("请选择 H2 本地存储的普通表。");
            if (a==A::ExportSql) {
                if (task.path.isEmpty()) fail("请选择导出文件。");
                const auto statements=readH2Script(*db,connection,task.node,cancel,task.withData);
                QSaveFile file(task.path);
                if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
                for (auto statement:statements) {
                    if (cancel->load()) fail("H2 导出已停止。");
                    if (!statement.endsWith(';')) statement+=';';
                    const auto bytes=(statement+'\n').toUtf8();
                    if (file.write(bytes)!=bytes.size()) fail(file.errorString());
                }
                if (cancel->load() || !file.commit()) fail(cancel->load()?QString("H2 导出已停止。"):file.errorString());
                out.applied=true;
                out.report="已保存 H2 原生 SQL 脚本。";
                return out;
            }
            if (a==A::CopyStructure || a==A::CopyData) {
                const auto result=db->execute(sql,{},cancel);
                out.cancelled=result.cancelled;
                out.error=result.error;
                out.rows=result.affectedRows;
                out.commitUnknown=result.executionUnknown || result.cancelled;
                out.applied=out.error.isEmpty() && !out.cancelled && !out.commitUnknown;
                if (out.applied) out.report="已通过 H2 CTAS 复制列。主外键、索引与触发器请按新表用途配置。";
                return out;
            }
        }
        if (usesInformixObjectCatalog(p.driver) &&
            (task.node.database.isEmpty() || informixDatabase(*db,cancel)!=task.node.database))
            fail("JDBC 会话未连接到所选 Informix 数据库。");
        if (p.driver==K::Phoenix && (a==A::GrantPrivileges || a==A::TablePrivileges)) {
            if (!phoenixGlobalSession(*db,cancel)) fail("请在 Phoenix 全局会话中管理 HBase 权限。");
            if (a==A::TablePrivileges) {
                out.result=db->jdbcMetadata(JdbcMetadata::PhoenixTablePermissions,task.node.schema,task.node.object,
                    {5000,8*1024*1024,65536},cancel);
                if (out.result.cancelled || cancel->load()) fail("操作已停止。");
                if (!out.result.error.isEmpty()) fail(out.result.error);
                out.applied=true;
                out.report=out.result.truncated ? "HBase 权限目录已达到读取上限。" : "已读取 HBase 表级权限。";
                return out;
            }
        }
        if (p.driver==K::DuckDb && (tableActionWrites(a) || a==A::ExportSql)) {
            const auto context=checked(*db,"SELECT current_database(), current_schema()",cancel).rows.value(0);
            auto current=task.node;
            current.database=context.value(0).toString();
            if (current.schema.isEmpty()) current.schema=context.value(1).toString();
            if ((!task.node.database.isEmpty() && task.node.database!=current.database && task.node.database!=p.database) ||
                queryEditTableIdentity(*db,current,cancel,p.driver).isEmpty()) fail("请选择当前 DuckDB 文件中的普通表。");
        }
        if (p.driver==K::Phoenix && a==A::ImportCsv) {
            if (task.maxRows<1) fail("导入行数上限无效。");
            const auto table=readTableDefinition(*db,connection,task.node,cancel,false);
            const auto keys=primaryKeyColumns(table);
            if (keys.isEmpty()) fail("CSV 导入需要完整的 Phoenix 行键。");
            QFile file(task.path);
            if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
            if (file.peek(3)==QByteArray::fromHex("efbbbf")) file.read(3);
            QVector<CsvField> row;
            if (!csvRow(file,row,cancel)) fail("CSV 文件为空。");
            QVector<TableColumn> fields;
            QStringList names;
            QSet<QString> selected;
            for (const auto& heading:row) {
                const auto name=decode(heading.value);
                const auto field=std::find_if(table.columns.cbegin(),table.columns.cend(),
                    [&](const auto& candidate){return candidate.name==name;});
                if (field==table.columns.cend() || !field->protectedReason.isEmpty() || selected.contains(name))
                    fail("CSV 含未知、重复或受保护的字段："+name);
                selected.insert(name);
                names<<(field->attributes.isEmpty()?QString{}:quoteIdentifier(field->attributes,p.driver)+".")+
                    quoteIdentifier(name,p.driver);
                fields<<*field;
            }
            for (const auto key:keys)
                if (!selected.contains(table.columns[key].name)) fail("CSV 表头必须包含完整行键。");
            const auto prefix="UPSERT INTO "+tableQualifiedName(p,table.node)+" ("+names.join(", ")+") VALUES (";
            QStringList statements;
            qsizetype bytes=0;
            while (csvRow(file,row,cancel)) {
                if (statements.size()>=std::min(task.maxRows,10000) || row.size()!=fields.size())
                    fail("CSV 列数不一致或超出 Phoenix 单次导入行数上限。");
                QStringList values;
                for (qsizetype i=0;i<fields.size();++i) {
                    QVariant value;
                    if (row[i].quoted || row[i].value!="\\N") value=decode(row[i].value);
                    if (fields[i].primaryKey && (value.isNull() || value.toString().isEmpty()))
                        fail("CSV 每行都必须包含非空的完整行键。");
                    values<<phoenixScalarSql(value,fields[i].type);
                }
                statements<<prefix+values.join(", ")+")";
                bytes+=statements.back().toUtf8().size();
                if (bytes>8*1024*1024) fail("Phoenix 待写入 SQL 超过 8 MiB。");
            }
            const auto fresh=readTableDefinition(*db,connection,task.node,cancel,false);
            if (fresh.node.tableProperties.value("phoenixSequence")!=table.node.tableProperties.value("phoenixSequence") ||
                !sameTableStructure(fresh,table)) fail("导入前检测到表定义已变化。");
            for (const auto& statement:statements) {
                if (cancel->load()) fail("导入已停止。");
                irreversibleStarted=true;
                checked(*db,statement,cancel);
                ++out.rows;
                if (backgroundProgress && out.rows%50==0)
                    backgroundProgress({out.rows,statements.size(),TaskUnit::Rows,"已提交 Phoenix 行"});
            }
            out.applied=true;
            out.report=QString("已提交 %1 条 UPSERT。").arg(out.rows);
            return out;
        }
        if (p.driver==K::GBase8a && a==A::ImportCsv) {
            const auto schema=readTableDefinition(*db,connection,task.node,cancel,false);
            if (schema.engine!="EXPRESS") fail("请选择 EXPRESS 用户表导入。");
            QFile file(task.path);
            if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
            if (file.peek(3)==QByteArray::fromHex("efbbbf")) file.read(3);
            QVector<CsvField> row;
            if (!csvRow(file,row,cancel)) fail("CSV 文件为空。");
            QVector<TableColumn> fields;
            QStringList columns;
            for (const auto& heading:row) {
                const auto name=decode(heading.value);
                const auto field=std::find_if(schema.columns.cbegin(),schema.columns.cend(),
                    [&](const auto& candidate){return candidate.name==name;});
                if (field==schema.columns.cend() || !field->protectedReason.isEmpty() || columns.contains(quoteIdentifier(name,p.driver)))
                    fail("CSV 含未知、重复或存储引擎专用字段："+name);
                columns<<quoteIdentifier(name,p.driver);
                fields<<*field;
            }
            QStringList rows;
            qsizetype bytes=0;
            while (csvRow(file,row,cancel)) {
                if (rows.size()>=std::min(10000,task.maxRows) || row.size()!=fields.size())
                    fail("CSV 列数不一致或超出单条 INSERT 的行数上限。");
                QStringList values;
                for (qsizetype i=0;i<fields.size();++i) {
                    QVariant value;
                    if (row[i].quoted || row[i].value!="\\N") value=decode(row[i].value);
                    values<<olapValue(value,fields[i].type);
                }
                rows<<"("+values.join(", ")+")";
                bytes+=rows.back().toUtf8().size()+2;
                if (bytes>8*1024*1024) fail("CSV 超出单条 INSERT 的大小上限。");
            }
            if (!rows.isEmpty()) {
                const auto fresh=readTableDefinition(*db,connection,task.node,cancel,false);
                if (fresh.rawSql!=schema.rawSql) fail("导入前检测到表定义已变化。");
                irreversibleStarted=true;
                checked(*db,"INSERT INTO "+tableQualifiedName(p,schema.node)+" ("+columns.join(", ")+") VALUES "+rows.join(", "),cancel);
            }
            out.rows=rows.size();
            out.applied=true;
            out.report=QString("已导入 %1 行。").arg(out.rows);
            return out;
        }
        if (hasAnalyticalJdbcWorkbench(p.driver) && (a==A::CopyStructure || a==A::CopyData || a==A::ExportCsv || a==A::ExportSql)) {
            const auto schema=readTableDefinition(*db,connection,task.node,cancel,false);
            const auto relation=tableQualifiedName(p,schema.node);
            if (a==A::CopyStructure || a==A::CopyData) {
                QStringList fields;
                for (const auto& column:schema.columns) {
                    if (!column.protectedReason.isEmpty()) fail("含生成字段的表请按原生流程复制。");
                    fields<<quoteIdentifier(column.name,p.driver);
                }
                checked(*db,sql,cancel);
                irreversibleStarted=true;
                if (a==A::CopyData && p.driver!=K::Teradata) {
                    destination.object=task.targetName;
                    const auto columns=fields.join(", ");
                    out.rows=checked(*db,"INSERT INTO "+tableQualifiedName(p,destination)+" ("+columns+
                        ") SELECT "+columns+" FROM "+relation,cancel).affectedRows;
                }
                out.applied=true;
                out.report="已复制为 "+task.targetName+"。";
                return out;
            }
            if (task.path.isEmpty()) fail("请选择输出文件。");
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            const auto write=[&](const QByteArray& bytes) {
                if (cancel->load()) fail("导出已停止。");
                if (output.write(bytes)!=bytes.size()) fail(output.errorString());
            };
            if (a==A::ExportSql) {
                if (p.driver==K::Exasol) {
                    auto structure=readTableDefinition(*db,p,schema.node,cancel,true);
                    structure.exists=false;
                    for (auto& column:structure.columns) column.originalName.clear();
                    for (auto& object:structure.objects) object.originalName.clear();
                    write(analyticalJdbcTableChanges(p,{},structure).join(";\n").toUtf8()+";\n");
                } else {
                    const auto ddl=checked(*db,analyticalJdbcDefinitionSql(p,schema.node),cancel,{512,16*1024*1024,2*1024*1024});
                    if (ddl.rows.isEmpty() || ddl.truncated || ddl.cellTruncated) fail("未取得完整建表定义。");
                    if (p.driver==K::GBase8a) {
                        auto text=ddl.rows.front().value(1).toString().trimmed();
                        if (text.isEmpty()) fail("未读取到 GBase 8a 建表语句。");
                        if (!text.endsWith(';')) text+=';';
                        write(text.toUtf8()+"\n");
                    } else for (const auto& row:ddl.rows) write(row.value(0).toString().toUtf8()+"\n");
                }
            }
            if (a==A::ExportCsv || task.withData) {
                const auto limit=std::clamp(task.maxRows,1,100000);
                auto snapshot=checked(*db,"SELECT * FROM "+relation,cancel,{limit,64*1024*1024,1024*1024});
                if (snapshot.truncated || snapshot.cellTruncated) fail("表超出单次导出上限。请缩小查询范围后导出。");
                if (a==A::ExportSql) {
                    const auto inserts=projectTableInsert(snapshot,schema,p.driver).result;
                    write(exportInsertRows(inserts,p.driver,analyticalJdbcDatabaseScope(p.driver)?schema.node.database:schema.node.schema,
                        schema.node.object,cancel));
                } else {
                    output.cancelWriting();
                    const auto result=exportResultFile(task.path,snapshot,ResultExportFormat::Csv,p.driver,{}, {cancel,backgroundProgress});
                    if (result.cancelled || cancel->load()) fail("导出已停止。");
                    if (!result.error.isEmpty()) fail(result.error);
                }
                out.rows=snapshot.rows.size();
            }
            if (a==A::ExportSql && !output.commit()) fail(output.errorString());
            out.applied=true;
            out.report="已保存 "+task.path;
            return out;
        }
        const bool databend=p.driver==K::Databend;
        const bool olap=hasOlapWorkbench(p.driver);
        const bool singleRequestTransport=p.driver==K::ClickHouse || databend || olap;
        if (singleRequestTransport && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto current=readTableDefinition(*db,connection,task.node,cancel,false);
            if ((!task.node.key.isEmpty() && task.node.key!=current.node.key) ||
                current.engine.contains("View",Qt::CaseInsensitive) || (databend && current.engine!="FUSE") || (olap && current.engine!="OLAP"))
                fail("目标表已变化，请刷新目录。");
        }
        if (singleRequestTransport && (a==A::CopyStructure || a==A::CopyData || a==A::ImportCsv || a==A::ExportCsv || a==A::ExportSql)) {
            const auto source=readTableDefinition(*db,connection,task.node,cancel,false);
            auto target=source.node;
            target.object=task.targetName;
            const auto relation=tableQualifiedName(connection,source.node);
            const bool local=olap ? source.engine=="OLAP" : databend ? source.engine=="FUSE" :
                source.engine=="Memory" || (source.engine.endsWith("MergeTree") &&
                    !source.engine.startsWith("Replicated") && !source.engine.startsWith("Shared"));
            if (source.rawSql.startsWith("CREATE VIEW",Qt::CaseInsensitive) ||
                source.engine.contains("View",Qt::CaseInsensitive)) fail("请选择目录中的用户表。");
            if (a==A::CopyStructure || a==A::CopyData) {
                if (!local) fail("含外部或共享存储的表需要通过原生 SQL 复制。");
                if (databend) {
                    irreversibleStarted=true;
                    const auto name=tableQualifiedName(connection,target);
                    checked(*db,"CREATE TABLE "+name+(a==A::CopyData?" CLONE ":" LIKE ")+relation,cancel);
                    out.applied=true;
                    out.report="已复制为 "+target.object+"。";
                    return out;
                }
                QStringList fields;
                for (const auto& field:source.columns)
                    if (clickHouseStoredField(field) && !(olap && field.attributes.contains("GENERATED",Qt::CaseInsensitive)))
                        fields << quoteIdentifier(field.name,p.driver);
                if (fields.isEmpty()) fail("没有可复制的存储字段。");
                const auto name=tableQualifiedName(connection,target);
                irreversibleStarted=true;
                checked(*db,"CREATE TABLE "+name+(olap?" LIKE ":" AS ")+relation,cancel);
                if (a==A::CopyData) {
                    const auto columns=fields.join(", ");
                    checked(*db,"INSERT INTO "+name+" ("+columns+") SELECT "+columns+" FROM "+relation,cancel);
                }
                out.applied=true;
                out.report="已复制为 "+target.object+"。";
                return out;
            }
            if (task.path.isEmpty()) fail("请选择文件。");
            if (a==A::ImportCsv) {
                if (!local) fail("请选择可写用户表导入 CSV。");
                if (task.maxRows<1 || task.maxRows>1000000) fail("导入行数上限无效。");
                QFile file(task.path);
                if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
                if (file.peek(3)==QByteArray::fromHex("efbbbf")) file.read(3);
                QVector<CsvField> row;
                if (!csvRow(file,row,cancel)) fail("CSV 文件为空。");
                QVector<TableColumn> fields;
                QStringList names;
                for (const auto& cell:row) {
                    const auto name=decode(cell.value);
                    const auto field=std::find_if(source.columns.cbegin(),source.columns.cend(),[&](const auto& candidate) {
                        return candidate.name==name;
                    });
                    if (field==source.columns.cend() || !clickHouseStoredField(*field) ||
                        (olap ? field->attributes.contains("GENERATED",Qt::CaseInsensitive) : databend ? !field->protectedReason.isEmpty() : !clickHouseCachedScalar(field->type)) || names.contains(name))
                        fail("CSV 表头包含未知、重复或不可无损导入的字段："+name);
                    fields<<*field;
                    names<<name;
                }
                for (auto& name:names) name=quoteIdentifier(name,p.driver);
                const auto columns=names.join(", ");
                QStringList selections;
                qsizetype bytes=0;
                while (csvRow(file,row,cancel)) {
                    if (selections.size()>=std::min(task.maxRows,10000) || row.size()!=fields.size())
                        fail("CSV 列数不一致或超过 ClickHouse 单批行数限制。");
                    QStringList values;
                    for (qsizetype i=0;i<row.size();++i) {
                        const auto& cell=row[i];
                        QVariant value;
                        if (cell.quoted || cell.value!="\\N") {
                            if ((fields[i].type.contains("String")) && cell.value.startsWith("base64:") && !cell.quoted) {
                                const auto raw=QByteArray::fromBase64(cell.value.mid(7));
                                if (raw.toBase64()!=cell.value.mid(7)) fail("CSV 二进制值的 Base64 格式无效。");
                                value=raw;
                            } else value=decode(cell.value);
                        }
                        values << (olap?olapValue(value,fields[i].type):databend?databendScalar(value,fields[i].type):clickHouseCachedValue(value,fields[i].type));
                    }
                    selections << "SELECT "+values.join(", ");
                    bytes+=selections.back().toUtf8().size()+11;
                    if (bytes>(databend?384*1024:8*1024*1024)) fail("CSV 单批 SQL 超过当前连接的请求上限。");
                }
                if (!selections.isEmpty()) {
                    const auto fresh=readTableDefinition(*db,connection,source.node,cancel,false);
                    if (fresh.node.key!=source.node.key || fresh.rawSql!=source.rawSql)
                        fail("表结构已变化，请重新导入。");
                    irreversibleStarted=true;
                    checked(*db,"INSERT INTO "+relation+" ("+columns+") "+selections.join(" UNION ALL "),cancel);
                }
                out.rows=selections.size();
                out.applied=true;
                out.report=QString("已导入 %1 行。").arg(out.rows);
                return out;
            }
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            const auto write=[&](const QByteArray& bytes) {
                if (cancel->load()) fail("导出已停止。");
                if (output.write(bytes)!=bytes.size()) fail(output.errorString());
            };
            if (a==A::ExportSql) write((source.rawSql+";\n").toUtf8());
            if (a==A::ExportCsv || task.withData) {
                QStringList fields;
                for (const auto& field:source.columns) {
                    if (a==A::ExportSql && (!clickHouseStoredField(field) || (databend && !field.protectedReason.isEmpty()) || (olap && field.attributes.contains("GENERATED",Qt::CaseInsensitive)))) continue;
                    if (!databend && !olap && !clickHouseCachedScalar(field.type))
                        fail("此字段需要使用 ClickHouse 原生导出格式："+field.name);
                    fields<<quoteIdentifier(field.name,p.driver);
                }
                if (fields.isEmpty()) fail("没有可导出的字段。");
                const auto snapshot=db->execute("SELECT "+fields.join(", ")+" FROM "+relation,
                    {std::clamp(task.maxRows,1,100000),64*1024*1024,1024*1024},cancel);
                if (snapshot.cancelled || cancel->load()) fail("导出已停止。");
                if (!snapshot.error.isEmpty()) fail(snapshot.error);
                if (snapshot.truncated || snapshot.cellTruncated) fail("导出超过单次快照上限，请缩小查询范围。");
                if (a==A::ExportCsv) {
                    const auto csvLine=[&](const QVector<QVariant>& values) {
                        QList<QByteArray> encoded;
                        for (const auto& value:values) {
                            if (value.userType()==QMetaType::QByteArray) encoded<<"base64:"+value.toByteArray().toBase64();
                            else encoded<<csvValue(value);
                        }
                        write(encoded.join(',')+"\r\n");
                    };
                    QVector<QVariant> header;
                    for (const auto& field:snapshot.columns) header<<field;
                    csvLine(header);
                    for (const auto& row:snapshot.rows) csvLine(row);
                } else write(exportInsertRows(snapshot,p.driver,source.node.database,source.node.object,cancel));
                out.rows=snapshot.rows.size();
            }
            if (cancel->load() || !output.commit()) fail(cancel->load()?QString("导出已停止。"):output.errorString());
            out.applied=true;
            out.report=QString("已保存导出文件，包含 %1 行。").arg(out.rows);
            return out;
        }
        if (p.driver==K::BigQuery) {
            const auto table=readBigQueryTable(*db,connection,task.node,cancel,a==A::ExportSql || a==A::ReverseModel);
            if (tableActionWrites(a) && !((a==A::GenerateData && task.generation.preview) || table.node.detail=="TABLE"))
                fail("请从 BigQuery 原生表执行写入操作。");
            const auto relation=bigQueryRelationName(connection,table.node);
            if (a==A::TablePrivileges) {
                auto dataset=table.node;
                dataset.kind="schema";
                const auto scope=readBigQueryMetadata(*db,dataset,cancel);
                static const QRegularExpression region("^[a-zA-Z0-9-]{1,80}$");
                if (!region.match(scope.detail).hasMatch()) fail("BigQuery 数据集位置无效。");
                out.result=checked(*db,"SELECT grantee,privilege_type FROM "+bigQueryIdentifier(table.node.database)+
                    "."+bigQueryIdentifier("region-"+scope.detail.toLower())+".INFORMATION_SCHEMA.OBJECT_PRIVILEGES "+
                    "WHERE object_schema="+bigQueryString(table.node.schema)+" AND object_name="+bigQueryString(table.node.object),
                    cancel,{4096,2*1024*1024,8192});
                out.applied=true;
                return out;
            }
            if (a==A::ImportCsv) {
                QFile input(task.path);
                if (!input.open(QIODevice::ReadOnly)) fail(input.errorString());
                if (input.size()>4*1024*1024) fail("BigQuery 单次 CSV 导入上限为 4 MiB。");
                if (input.peek(3)==QByteArray::fromHex("efbbbf")) input.read(3);
                QVector<CsvField> values;
                if (!csvRow(input,values,cancel)) fail("CSV 缺少字段标题。");
                const auto decode=[](const QByteArray& encoded) {
                    const auto result=QString::fromUtf8(encoded);
                    if (result.toUtf8()!=encoded) fail("CSV 文件需要使用有效的 UTF-8 编码。");
                    return result;
                };
                QVector<int> fields;
                for (const auto& heading : values) {
                    const auto name=decode(heading.value);
                    const auto field=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& column) {
                        return column.name==name;
                    });
                    if (field==table.columns.cend() || !bigQueryScalarColumn(*field))
                        fail("CSV 列不是可写 BigQuery 标量字段："+name);
                    const auto index=int(std::distance(table.columns.cbegin(),field));
                    if (fields.contains(index)) fail("CSV 含重复列："+name);
                    fields<<index;
                }
                QVector<QVector<QVariant>> rows;
                while (csvRow(input,values,cancel)) {
                    if (rows.size()>=1000 || values.size()!=fields.size())
                        fail("BigQuery 单次 CSV 导入最多 1000 行，字段数必须与标题一致。");
                    QVector<QVariant> row;
                    for (int i=0;i<values.size();++i) {
                        const auto& value=values[i];
                        if (!value.quoted && value.value=="\\N") row<<QVariant{};
                        else if (table.columns[fields[i]].type.section('(',0,0)=="BYTES") {
                            const auto bytes=QByteArray::fromBase64Encoding(value.value.mid(7),QByteArray::AbortOnBase64DecodingErrors);
                            if (!value.value.startsWith("base64:") || !bytes) fail("BigQuery BYTES 列需要 base64: 编码。");
                            row<<bytes.decoded;
                        } else row<<decode(value.value);
                    }
                    rows<<std::move(row);
                }
                if (rows.isEmpty()) fail("CSV 不含任何数据行。");
                const auto result=appendBigQueryRows(*db,connection,table,fields,rows,cancel);
                out.rows=result.inserted;
                out.error=result.error;
                out.commitUnknown=result.commitUnknown;
                out.rolledBack=result.rolledBack;
                out.cancelled=result.cancelled;
                out.applied=out.rows==rows.size() && !out.cancelled && out.error.isEmpty();
                out.report=QString("已确认导入 BigQuery %1 行。").arg(out.rows);
                return out;
            }
            if (a==A::ExportCsv || a==A::ExportSql) {
                QSaveFile output(task.path);
                if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
                const auto write=[&](const QByteArray& bytes) {
                    if (cancel->load()) fail("BigQuery 导出已停止。");
                    if (output.write(bytes)!=bytes.size()) fail(output.errorString());
                };
                if (a==A::ExportSql) {
                    auto ddl=table.rawSql.trimmed();
                    if (ddl.isEmpty()) fail("BigQuery 未返回完整表定义。");
                    if (!ddl.endsWith(';')) ddl+=';';
                    write((ddl+"\n").toUtf8());
                    for (const auto& object : table.objects) {
                        if (object.kind!=TableObjectKind::Index || object.sql.isEmpty()) continue;
                        auto index=object.sql.trimmed();
                        if (!index.endsWith(';')) index+=';';
                        write((index+"\n").toUtf8());
                    }
                }
                if (a==A::ExportCsv || task.withData) {
                    const auto maxRows=qBound(1,task.maxRows,100000);
                    const auto data=checked(*db,"SELECT * FROM "+relation,cancel,{maxRows,64*1024*1024,1048576});
                    if (data.truncated || data.cellTruncated) fail("BigQuery 数据超出单次完整导出上限，请用查询限定范围。");
                    if (a==A::ExportSql) {
                        write(exportInsertRows(data,K::BigQuery,table.node.schema,table.node.object,cancel,false,table.node.database));
                    } else {
                        const auto line=[&](const QVector<QVariant>& row) {
                            QByteArray bytes;
                            for (int i=0;i<row.size();++i) {
                                if (i) bytes+=',';
                                bytes+=csvValue(row[i]);
                            }
                            write(bytes+"\r\n");
                        };
                        QVector<QVariant> headers;
                        for (const auto& name : data.columns) headers<<name;
                        line(headers);
                        for (const auto& row : data.rows) line(row);
                    }
                    out.rows=data.rows.size();
                }
                if (!output.commit()) fail(output.errorString());
                out.applied=true;
                out.report=QString("已保存 BigQuery 导出文件，包含 %1 行。").arg(out.rows);
                return out;
            }
        }
        if (p.driver==K::Access && (tableActionWrites(a) || a==A::Check)) {
            const auto source=readAccessTable(*db,task.node,cancel,a==A::Check);
            if (tableActionWrites(a) && !accessLocalTable(source.node))
                fail("请在当前 Access 文件的本地表上执行此操作。");
            if (a==A::CopyStructure || a==A::CopyData) {
                irreversibleStarted=true;
                out.result=checked(*db,sql,cancel);
                out.applied=true;
                out.report="已复制查询字段结构"+QString(a==A::CopyData ? "和数据。" : "。");
                return out;
            }
        }
        if (p.driver==K::ManticoreSearch && tableActionWrites(a)) {
            const auto rows=checked(*db,"SHOW TABLES LIKE "+manticoreText(task.node.object),cancel);
            const auto found=std::find_if(rows.rows.cbegin(),rows.rows.cend(),[&](const auto& row){return row.value(0).toString()==task.node.object;});
            if (found==rows.rows.cend()) fail("Manticore 目录中的表已变化，请刷新后重试。");
            const auto type=found->value(1).toString().toLower();
            if ((type=="local" || type=="template") && a!=A::GrantPrivileges)
                fail("普通索引和模板由 Manticore 服务端配置管理。");
            const bool localWrite=a==A::Rename || a==A::DeleteRows || a==A::Truncate || a==A::CopyStructure ||
                a==A::CopyData || a==A::ImportCsv || (a==A::GenerateData && !task.generation.preview);
            if (localWrite && type!="rt") fail("请选择本地实时搜索表执行此操作。");
            if (a==A::CopyStructure || a==A::CopyData) {
                irreversibleStarted=true;
                out.result=checked(*db,sql,cancel);
                out.applied=true;
                out.report="已创建搜索表。";
                return out;
            }
        }
        if (p.driver == K::ScyllaDb && (tableActionWrites(a) || a == A::ExportSql))
            requireWritableCqlTable(*db, connection, task.node, cancel);
        if (cql && (a == A::Truncate || a == A::GrantPrivileges))
            readCqlDataSchema(*db, connection, task.node, cancel);
        if (impala && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto table=readImpalaTable(*db,connection,task.node,cancel,false);
            const bool kudu=table.engine=="KUDU",iceberg=table.engine=="ICEBERG";
            if (a==A::DeleteRows && !kudu && !iceberg)
                fail("Impala 行级删除适用于 Kudu 或支持 DELETE 的 Iceberg 表。");
            if (a==A::Truncate && (kudu || table.node.detail=="EXTERNAL_TABLE"))
                fail("请选择支持 TRUNCATE 的 Impala 托管表。");
            if (a==A::Repair && (kudu || iceberg ||
                table.node.tableProperties.value("impalaPartitionColumns").toStringList().isEmpty()))
                fail("Impala 只恢复文件分区表的目录。");
            if (a==A::Optimize && !iceberg) fail("Impala OPTIMIZE 适用于 Iceberg 表。");
            if (a==A::ImportCsv || a==A::GenerateData) {
                const auto strict=db->execute("SET ABORT_ON_ERROR=true",{},cancel);
                if (!strict.error.isEmpty() || strict.cancelled) fail(strict.error);
                if (kudu) {
                    const auto option=db->execute("SET ENABLE_KUDU_TRANSACTION=true",{},cancel);
                    if (!option.error.isEmpty() || option.cancelled) fail(option.error);
                }
            }
        }
        if (spark && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto exact=readSparkTable(*db,connection,task.node,cancel,false);
            const bool partitioned=!exact.node.tableProperties.value("sparkPartitionColumns").toStringList().isEmpty();
            if (a==A::DeleteRows && !QStringList{"DELTA","ICEBERG"}.contains(exact.engine))
                fail("Spark DELETE 需要支持行级删除的 Delta 或 Iceberg 表。");
            if (a==A::Truncate && exact.node.detail.compare("MANAGED",Qt::CaseInsensitive)!=0 && exact.engine!="DELTA")
                fail("请选择支持 TRUNCATE 的 Spark 托管表。");
            if (a==A::Repair && (!partitioned || exact.engine=="DELTA" || exact.engine=="ICEBERG"))
                fail("Spark 分区修复适用于文件分区目录。Delta 和 Iceberg 使用自身的清单。");
            if (a==A::Optimize && exact.engine!="DELTA")
                fail("此 OPTIMIZE 操作适用于 Spark Delta 表。");
        }
        if (transwarp && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto exact=readTranswarpTable(*db,connection,task.node,cancel,false);
            const auto transactionType=transwarpTransactionType(p.driver,exact);
            if (a==A::Rename && exact.engine=="TORC")
                fail("Inceptor TORC 表改名会丢失事务信息。请通过备份和迁移改名。");
            if ((a==A::DeleteRows || a==A::ImportCsv || a==A::GenerateData || a==A::Optimize) &&
                transactionType.isEmpty())
                fail("此操作需要受支持的托管事务表。");
            if (a==A::Truncate && exact.node.detail!="MANAGED_TABLE")
                fail("请选择托管表。");
            if (p.driver==K::ArgoDb && (a==A::ImportCsv || a==A::GenerateData) && !argoInsertRejectsDuplicates(exact))
                fail("当前 Holodesk Rowkey 冲突策略会覆盖已有数据。批量追加需要 conflict 策略。");
            if (a==A::DeleteRows || a==A::ImportCsv || a==A::GenerateData)
                checked(*db,"SET transaction.type="+transactionType,cancel);
        }
        if (p.driver==K::Hive && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto exact=readHiveTable(*db,connection,task.node,cancel,false);
            const bool partitioned=!exact.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty();
            const bool transactional=exact.node.tableProperties.value("transactional").toString().toLower()=="true";
            if ((a==A::DeleteRows || a==A::ImportCsv || a==A::GenerateData) && !hiveWritableTable(exact))
                fail("此 Hive 批量写入操作需要未分区的托管 ORC 完整 ACID 表。");
            if (a==A::Truncate && exact.node.detail!="MANAGED_TABLE")
                fail("只能使用此操作清空 Hive 托管表。");
            if (a==A::Repair && !partitioned) fail("Hive 仅为分区表修复分区目录。");
            if (a==A::Optimize && (!transactional || partitioned))
                fail("请选择未分区的 Hive 事务表，分区表请从原生分区操作提交压缩。");
        }
        if (p.driver==K::DatabricksSql && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto exact=readDatabricksObject(*db,connection,task.node,cancel);
            if (QStringList{"FOREIGN","STREAMING_TABLE"}.contains(exact.detail))
                fail("联合目录表和流式表请通过其原生管理入口修改。");
            if (a==A::ImportCsv || a==A::GenerateData) {
                const auto structure=readDatabricksTable(*db,connection,exact,cancel,false);
                if (!databricksManagedTable(exact) || !structure.node.tableProperties.value("databricksCatalogCommits").toBool())
                    fail("批量写入需要启用 Catalog commits 的 Unity Catalog 托管表。");
            }
        }
        if (p.driver==K::Snowflake && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            const auto exact=readSnowflakeObject(*db,connection,task.node,cancel);
            if (!snowflakeWritableTable(exact) || (!task.node.key.isEmpty() && exact.key!=task.node.key))
                fail("该表不可写或目录身份已变化，请刷新后重试。");
        }
        if (hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver) ||
            usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver))
            requirePostgresJdbcDatabase(*db,task.node.database,cancel,p.driver);
        if (p.driver==K::CockroachDb && (a==A::CopyData || a==A::CopyStructure)) {
            out.rows=copyCockroachTable(*db,task.node,task.targetName,{cancel,backgroundProgress},a==A::CopyData);
            out.applied=true;
            out.report=QString("已复制为 %1，复制 %2 行。").arg(task.targetName).arg(out.rows);
            return out;
        }
        if (sqlServerTransfer) {
            const TaskContext context{cancel, backgroundProgress};
            if (a == A::ExportSql) {
                if (task.path.isEmpty()) fail("请选择输出文件。");
                QSaveFile output(task.path);
                if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
                writeSqlServerSchemaSql(*db, connection, task.node, output, context, task.withData);
                if (cancel->load()) fail("导出已停止。");
                if (!output.commit()) fail(output.errorString());
                out.report = "已保存 SQL 文件 " + task.path;
            } else {
                out.rows = copySqlServerTable(*db, connection, task.node, task.targetName, context, a == A::CopyData);
                out.report = QString("已复制为 %1，复制 %2 行。").arg(task.targetName).arg(out.rows);
            }
            out.applied = true;
            return out;
        }
        const bool needsDistributedTransaction = a == A::CopyData || a == A::DeleteRows || a == A::ImportCsv ||
            (a == A::GenerateData && !task.generation.preview);
        if (p.driver == K::TdSql && needsDistributedTransaction && !tdSqlSupportsDistributedTransactions(*db))
            fail("此操作需要提供分布式事务的 TDSQL MySQL 5.7 或以上版本。");
        if (p.driver == K::Dolt && tableActionWrites(a) &&
            !(a == A::GenerateData && task.generation.preview))
            prepareDoltWrite(*db,connection.database,cancel);
        if (p.driver==K::Doltgres && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview)) {
            if (isSystemCatalogNode(p.driver,task.node)) fail("系统表仅供查看。");
            prepareDoltgresWrite(*db,connection.database,cancel);
        }
        if ((usesSchemaOnlyJdbc(p.driver) || p.driver==K::Db2) && !task.node.schema.isEmpty())
            applyQuerySchema(*db, p, task.node.schema, cancel);
        if (damengCascade) prepareDamengCascade(*db, cancel);
        if (p.driver == K::PolarDbX && tableActionWrites(a) && !(a == A::GenerateData && task.generation.preview)) {
            const auto relations = readPolarDbXRelations(*db,task.node.database,cancel);
            if (relations.cancelled || cancel->load()) fail("已停止");
            if (!relations.error.isEmpty()) fail(relations.error);
            if (relations.truncated || relations.cellTruncated ||
                std::none_of(relations.rows.cbegin(),relations.rows.cend(),[&](const auto& row) {
                    return row.value(0).toString()==task.node.object && row.value(1).toString()=="table";
                })) fail("请选择目录中的普通用户表。");
        }
        if (p.driver==K::GBase8a && a==A::GrantPrivileges) {
            const auto host=task.granteeHost.isEmpty()?QString("%"):task.granteeHost;
            const auto grantee=db->executeDefinition("SELECT User,Host FROM gbase.user WHERE User=? AND Host=?",
                {2,16384,4096},cancel,{task.grantee,host});
            if (cancel->load() || grantee.cancelled) fail("操作已停止。");
            if (!grantee.error.isEmpty()) fail(grantee.error);
            if (grantee.truncated || grantee.cellTruncated || grantee.rows.size()!=1 ||
                grantee.rows.front().value(0).toString()!=task.grantee || grantee.rows.front().value(1).toString()!=host)
                fail("GBase 8a 用户或用户组不存在，请核对名称和主机。");
        }
        auto run=[&](const QString& statement){return checked(*db,statement,cancel);};
        const auto changeTransaction = [&](TransactionAction action) {
            if (hasGaussDatabaseNode(p.driver)) return gaussTransaction(*db,action,cancel);
            if (p.driver==K::GBase8a && a==A::GenerateData) {
                run(action==TransactionAction::Begin?"START TRANSACTION":action==TransactionAction::Commit?"COMMIT":"ROLLBACK");
                return;
            }
            const auto result = db->transaction(action, cancel);
            if (result.cancelled || cancel->load()) fail("操作已停止");
            if (!result.error.isEmpty()) fail(result.error);
        };
        QString interSystemsWriteIdentity;
        if (isInterSystems(p.driver) && tableActionWrites(a) && !(a==A::GenerateData && task.generation.preview) &&
            !(p.driver==K::Cache && a==A::Analyze)) {
            const auto live=readInterSystemsTable(*db,connection,task.node,cancel,false);
            const bool ddl=a==A::Drop || a==A::Rename;
            if (live.node.key.isEmpty() || (ddl && !live.node.tableProperties.value("interSystemsDdlAllowed").toBool()) ||
                (!ddl && a!=A::GrantPrivileges && a!=A::Analyze &&
                 !live.node.tableProperties.value("interSystemsWritable").toBool()))
                fail("无法确认此表允许选定操作。");
            interSystemsWriteIdentity=live.node.key;
        }
        QString informixWriteIdentity;
        QString jdbcWriteIdentity;
        auto begin=[&]{
            if (p.driver==K::Db2 && transaction) return;
            if (p.driver == K::PolarDbX) run("SET SESSION TRANSACTION_POLICY='TSO'");
            if (usesInformixObjectCatalog(p.driver)) {
                informixWriteIdentity=informixTableIdentity(*db,task.node,cancel,p.driver);
                if (!informixLoggedDatabase(*db,task.node.database,cancel) || informixWriteIdentity.isEmpty())
                    fail("Informix 整批操作需要日志数据库中的普通事务表。");
                run("SET LOCK MODE TO WAIT 5");
            }
            if (usesVerifiedJdbcBaseTables(p.driver)) {
                jdbcWriteIdentity=verifiedJdbcTableIdentity(*db,p.driver,task.node,cancel);
                if (jdbcWriteIdentity.isEmpty()) fail("请选择可写的永久基表。");
            }
            if (isInterSystems(p.driver)) run("SET OPTION LOCK_TIMEOUT = 5");
            if (usesTableTransaction(p.driver)) changeTransaction(TransactionAction::Begin);
            else if(p.driver!=K::Oracle)
                run(mysql(p.driver) && p.driver != K::TdSql ? "START TRANSACTION" :
                    p.driver==K::SQLServer ? "BEGIN TRANSACTION" : "BEGIN");
            transaction=true;
            if (p.driver==K::Ignite3 && tableActionWrites(a) &&
                ignite3TableId(*db,task.node,cancel)!=igniteIdentity)
                fail("Ignite 3 目标表身份已变化，请刷新目录。");
            if (p.driver==K::Ignite2 && tableActionWrites(a) &&
                (ignite2TableIdentity(*db,task.node,cancel)!=igniteIdentity || !ignite2TransactionalTable(*db,task.node,cancel)))
                fail("Ignite 2 事务表或缓存身份已变化，请刷新目录。");
            if (isInterSystems(p.driver)) {
                run("START TRANSACTION");
                const auto lock="LOCK TABLE "+tableQualifiedName(connection,task.node)+
                    (tableActionWrites(a)?" IN EXCLUSIVE MODE WAIT 5":" IN SHARE MODE WAIT 5");
                run(lock);
                if (!interSystemsWriteIdentity.isEmpty()) {
                    const auto live=readInterSystemsTable(*db,connection,task.node,cancel,false);
                    if (live.node.key!=interSystemsWriteIdentity ||
                        !live.node.tableProperties.value("interSystemsWritable").toBool())
                        fail("目标表身份或写入能力已变化，请刷新后重试。");
                }
            }
            if (p.driver==K::Derby) {
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+(tableActionWrites(a)?" IN EXCLUSIVE MODE":" IN SHARE MODE"));
                if (tableActionWrites(a) && derbyTableId(*db,task.node,cancel)!=derbyIdentity)
                    fail("Derby 表在操作期间发生变化，请刷新后重试。");
            }
            if (p.driver==K::HsqlDb) {
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+(tableActionWrites(a)?" WRITE":" READ"));
                if (tableActionWrites(a) && !hsqlWritableBaseTable(*db,task.node,cancel))
                    fail("HyperSQL 表已变化，请刷新后重试。");
            }
            if (usesVerifiedJdbcBaseTables(p.driver)) {
                run(verifiedJdbcWriteLockSql(p.driver,tableQualifiedName(p,task.node),true));
                if (verifiedJdbcTableIdentity(*db,p.driver,task.node,cancel)!=jdbcWriteIdentity)
                    fail("目标表身份已变化，请刷新后重试。");
            }
            if (usesInformixObjectCatalog(p.driver)) {
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+" IN EXCLUSIVE MODE");
                if (informixTableIdentity(*db,task.node,cancel,p.driver)!=informixWriteIdentity)
                    fail("Informix 目标表身份已变化，请刷新后重试。");
            }
        };
        auto commit=[&]{
            if (!transaction) return;
            committing=true;
            if (usesTableTransaction(p.driver)) changeTransaction(TransactionAction::Commit);
            else run("COMMIT");
            transaction=false;
            committing=false;
        };
        const auto readDefinition = [&] {
            if ((usesVerifiedJdbcBaseTables(p.driver) || nativeCsv(p.driver) || typedTableData(p.driver)) && isSystemCatalogNode(p.driver, task.node) && a == A::ImportCsv)
                fail("不能通过导入工具修改系统表。");
            const auto definition = cql ? readCqlDataSchema(*db, connection, task.node, cancel)
            : readTableDefinition(*db,p,task.node,cancel,p.driver==K::Derby && a==A::ExportSql && task.withData);
            if (p.driver == K::DuckDb && !task.node.database.isEmpty() && definition.node.database != task.node.database)
                fail("当前 DuckDB 文件与目标表所在目录不一致。");
            if (p.driver == K::Firebird && a == A::ImportCsv &&
                definition.node.tableProperties.value("firebirdRelationType", -1).toInt() != 0)
                fail("CSV 批量导入适用于 Firebird 的普通持久表。");
            return definition;
        };
        if (p.driver==K::Dremio && a==A::TablePrivileges) {
            out.result=db->execute(sql,{10000,8*1024*1024,16384},cancel);
            out.error=out.result.error;
            out.cancelled=out.result.cancelled;
            if (!out.error.isEmpty() || out.cancelled) return out;
            if (out.result.truncated || out.result.cellTruncated) fail("Dremio 授权目录超过完整读取上限。");
            auto path=dremioPathParts(task.node.schema);
            path<<task.node.object;
            auto& rows=out.result.rows;
            rows.erase(std::remove_if(rows.begin(),rows.end(),[&](const auto& row) {
                return dremioPathParts(row.value(3).toString())!=path;
            }),rows.end());
            out.rows=rows.size();
            out.applied=true;
            return out;
        }
        if ((isTrinoFamily(p.driver) || p.driver==K::Dremio) && (a==A::ExportCsv || a==A::ExportSql)) {
            if ((p.driver!=K::Dremio && task.node.database.isEmpty()) || task.node.schema.isEmpty() || task.path.isEmpty())
                fail("请选择完整的表和导出文件。");
            const auto snapshot=[&]() {
                const auto data=db->execute("SELECT * FROM "+tableQualifiedName(connection,task.node),
                    {std::clamp(task.maxRows,1,100000),32*1024*1024,1024*1024},cancel);
                if (data.cancelled || cancel->load()) fail("导出已停止。");
                if (!data.error.isEmpty()) fail(data.error);
                if (data.truncated || data.cellTruncated)
                    fail("表数据超过一次完整查询的导出上限，请缩小查询后导出。");
                return data;
            };
            if (a==A::ExportSql) {
                const auto table=readTableDefinition(*db,connection,task.node,cancel,true);
                auto ddl=table.rawSql.trimmed();
                if (ddl.isEmpty()) fail("目标数据源未提供可完整导出的原生建表定义。");
                if (!ddl.endsWith(';')) ddl+=';';
                QSaveFile file(task.path);
                if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
                const auto write=[&](const QByteArray& bytes) {
                    if (cancel->load()) fail("导出已停止。");
                    if (file.write(bytes)!=bytes.size()) fail(file.errorString());
                };
                write((ddl+"\n\n").toUtf8());
                if (task.withData) {
                    auto data=snapshot();
                    const auto current=readTableDefinition(*db,connection,task.node,cancel,true);
                    if (!sameTableStructure(current,table) || data.columns.size()!=table.columns.size())
                        fail("导出期间表结构发生变化。");
                    data.columnTypes.clear();
                    for (int i=0;i<table.columns.size();++i) {
                        if (data.columns[i]!=table.columns[i].name) fail("导出字段顺序与表定义不一致。");
                        data.columnTypes << table.columns[i].type;
                    }
                    write(exportInsertRows(data,p.driver,task.node.schema,task.node.object,cancel,false,task.node.database));
                    out.rows=data.rows.size();
                }
                if (cancel->load() || !file.commit()) fail(cancel->load()?QString("导出已停止。"):file.errorString());
                out.applied=true;
                out.report=QString("已保存表定义及 %1 行数据。").arg(out.rows);
                return out;
            }
            const auto data=snapshot();
            const auto exported=exportResultFile(task.path,data,ResultExportFormat::Csv,p.driver,{},
                {cancel,backgroundProgress});
            out.applied=exported.error.isEmpty() && !exported.cancelled;
            out.cancelled=exported.cancelled;
            out.error=exported.error;
            out.rows=out.applied?data.rows.size():0;
            out.report=QString("已导出 %1 行。").arg(out.rows);
            return out;
        }
        if ((isTrinoFamily(p.driver) || p.driver==K::Dremio) &&
            (a==A::Truncate || a==A::Optimize || a==A::Rename || a==A::Drop || a==A::DeleteRows || a==A::CopyStructure || a==A::CopyData ||
             a==A::Analyze || a==A::GrantPrivileges || a==A::TablePrivileges)) {
            if (task.node.kind!="table") fail("请选择普通表。");
            readTableDefinition(*db,connection,task.node,cancel,true);
            if (cancel->load()) { out.cancelled=true; return out; }
            out.result=db->execute(sql,{},cancel);
            out.cancelled=out.result.cancelled;
            out.commitUnknown=tableActionWrites(a) && (out.result.executionUnknown || out.cancelled);
            out.error=out.result.error;
            out.rows=out.result.affectedRows;
            out.applied=out.error.isEmpty() && !out.cancelled && !out.commitUnknown;
            if (out.applied) out.report=tableActionName(a)+"完成。";
            return out;
        }
        if ((isTrinoFamily(p.driver) || p.driver==K::Dremio) && a==A::ImportCsv) {
            const bool dremio=p.driver==K::Dremio;
            if (p.http.enabled || task.node.kind!="table" || (!dremio && task.node.database.isEmpty()) ||
                task.node.schema.isEmpty() || task.node.schema.compare("system",Qt::CaseInsensitive)==0 ||
                isSystemCatalogNode(p.driver,task.node) || task.maxRows<1)
                fail("请选择可写用户表及有效导入范围。");
            const auto table=readTableDefinition(*db,connection,task.node,cancel,true);
            QFile file(task.path);
            if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
            if (dremio && !dremioIcebergTable(*db,task.node,cancel)) fail("仅 Iceberg 表可从 CSV 导入。");
            if (file.size()>4*1024*1024) fail("单次 CSV 导入文件不能超过 4 MiB。");
            if (file.peek(3)==QByteArray::fromHex("efbbbf")) file.read(3);
            QVector<CsvField> row;
            if (!csvRow(file,row,cancel)) fail("CSV 文件为空。");
            QVector<TableColumn> columns;
            QStringList targets, records;
            QVector<QVariant> bindings;
            for (const auto& entry : row) {
                const auto name=decode(entry.value);
                const auto field=std::find_if(table.columns.cbegin(),table.columns.cend(),
                    [&](const auto& item) { return item.name.compare(name,Qt::CaseInsensitive)==0; });
                if (field==table.columns.cend() || !(dremio ? dremioScalarType(field->type) : trinoScalarType(field->type)))
                    fail("目标表没有此标量字段："+name);
                const auto target=quoteIdentifier(field->name,p.driver);
                if (targets.contains(target)) fail("CSV 表头重复："+name);
                targets << target;
                columns << *field;
            }
            while (csvRow(file,row,cancel)) {
                if (row.size()!=columns.size()) fail("CSV 字段数与表头不一致。");
                if (records.size()>=std::min(task.maxRows,1000) || (records.size()+1)*row.size()>10000)
                    fail("单次导入最多 1000 行、10000 个字段值。");
                QStringList cells;
                for (int i=0;i<row.size();++i) {
                    QVariant value;
                    if (row[i].quoted || row[i].value!="\\N") {
                        if (columns[i].type.startsWith("varbinary",Qt::CaseInsensitive)) {
                            const auto encoded=row[i].value.mid(7);
                            const auto decoded=QByteArray::fromBase64(encoded);
                            if (!row[i].value.startsWith("base64:") || decoded.toBase64()!=encoded)
                                fail("二进制字段使用 base64: 编码。");
                            value=decoded.isEmpty()?QByteArray(""):decoded;
                        } else value=row[i].value.isEmpty()?QStringLiteral(""):decode(row[i].value);
                    }
                    cells << (dremio ? dremioScalarSql(value,columns[i].type) : bindDataColumn(bindings,value,p.driver,columns[i]));
                }
                records << "("+cells.join(", ")+")";
            }
            if (!records.isEmpty()) {
                const auto fresh=readTableDefinition(*db,connection,task.node,cancel,true);
                if (!sameTableStructure(table,fresh)) fail("目标表结构已变化，请重新读取。");
                if (cancel->load()) { out.cancelled=true; return out; }
                const auto insert="INSERT INTO "+tableQualifiedName(connection,table.node)+
                    " ("+targets.join(", ")+") VALUES "+records.join(", ");
                if (insert.toUtf8().size()>8*1024*1024) fail("导入语句超过 8 MiB。");
                const auto result=dremio ? db->execute(insert,{2,8192,1024},cancel) :
                    db->executeBound(insert,bindings,{},cancel);
                out.cancelled=result.cancelled;
                out.commitUnknown=result.executionUnknown || result.cancelled;
                out.error=result.error;
                if (!out.error.isEmpty() || out.cancelled || out.commitUnknown) return out;
                out.rows=dremio && !result.affectedRows && result.rows.size()==1 && result.columns.size()==1 ?
                    result.rows.front().value(0).toLongLong() : result.affectedRows;
                if (out.rows!=records.size()) {
                    out.commitUnknown=true;
                    out.error="服务器报告的行数与文件不一致，请核对后再执行。";
                    return out;
                }
            }
            out.applied=true;
            out.report=QString("已导入 %1 行。").arg(out.rows);
            return out;
        }
        if (usesRemoteSqliteDialect(p.driver) && a==A::ExportCsv) {
            auto snapshot = db->execute("SELECT * FROM " + tableQualifiedName(connection, task.node),
                                        {std::clamp(task.maxRows, 1, 100000),32*1024*1024,1024*1024}, cancel);
            if (snapshot.cancelled || cancel->load()) { out.cancelled=true; return out; }
            if (!snapshot.error.isEmpty()) fail(snapshot.error);
            if (snapshot.truncated || snapshot.cellTruncated)
                fail("整表超过单次 HTTP 导出上限。请在查询页缩小范围后导出。");
            const auto exported = exportResultFile(task.path, snapshot, ResultExportFormat::Csv, p.driver, {},
                                                   {cancel, backgroundProgress});
            out.applied = exported.error.isEmpty() && !exported.cancelled;
            out.cancelled = exported.cancelled;
            out.error = exported.error;
            out.rows = out.applied ? snapshot.rows.size() : 0;
            out.report = QString("已导出 %1 行。").arg(out.rows);
            return out;
        }
        if (p.driver==K::ScyllaDb && a==A::Check) {
            const auto table = readCqlDataSchema(*db, connection, task.node, cancel);
            const auto details = readCatalogObjectDetails(*db, connection, table.node, cancel);
            if (details.cancelled || cancel->load()) fail("操作已停止。");
            if (!details.error.isEmpty()) fail(details.error);
            const auto indexes = loadCqlIndexes(*db, table.node, cancel);
            if (indexes.cancelled || cancel->load()) fail("操作已停止。");
            if (!indexes.error.isEmpty() || indexes.truncated)
                fail("未能完整读取索引目录："+indexes.error);
            const auto& keys = table.node.tableProperties;
            out.result.columns = QStringList{"检查项", "结果"};
            out.result.rows = {
                {"对象", tableQualifiedName(connection, table.node)},
                {"表 ID", table.node.key},
                {"分区键", keys.value("cqlPartitionFields").toStringList().join(", ")},
                {"聚簇键", keys.value("cqlClusteringFields").toStringList().join(", ")},
                {"字段数量", table.columns.size()},
                {"索引数量", indexes.nodes.size()},
                {"建表定义", details.warning.isEmpty() ? QString("可读取") : details.warning}};
            out.report = "已核对表身份、字段和索引目录。";
            out.applied = true;
            return out;
        }
        if (p.driver==K::Phoenix && (a==A::CopyStructure || a==A::CopyData)) {
            PhoenixCopySql plan;
            const TaskContext context{cancel,backgroundProgress};
            preparePhoenixCopy(*db,connection,task.node,destination,context,plan);
            auto ddl=readTableDefinition(*db,connection,task.node,cancel,false);
            irreversibleStarted=true;
            run(plan.create);
            created=true;
            if (a==A::CopyData) {
                const auto current=readTableDefinition(*db,connection,task.node,cancel,false);
                if (current.node.tableProperties.value("phoenixSequence")!=ddl.node.tableProperties.value("phoenixSequence") ||
                    current.columns!=ddl.columns)
                    fail("Phoenix 源表结构已变化，已停止复制数据。");
                QStringList fields;
                for (const auto& field:ddl.columns) fields<<phoenixColumnName(field);
                if (fields.isEmpty()) fail("Phoenix 源表缺少可复制字段。");
                const auto list=fields.join(", ");
                out.rows=run("UPSERT INTO "+tableQualifiedName(p,destination)+" ("+list+") SELECT "+list+
                    " FROM "+tableQualifiedName(p,task.node)).affectedRows;
            }
            for (const auto& index:plan.indexes) run(index);
            out.applied=true;
            out.report="已复制 Phoenix 表 "+destination.object+"。";
        } else if (p.driver==K::Phoenix && a==A::ExportSql) {
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            out.rows=writePhoenixTable(*db,connection,task.node,output,task.withData,task.maxRows,{cancel,backgroundProgress});
            if (cancel->load()) fail("操作已停止。");
            if (!output.commit()) fail(output.errorString());
            out.applied=true;
            out.report=task.withData ? QString("已导出 Phoenix 结构和 %1 行。").arg(out.rows) : "已导出 Phoenix 表结构。";
        } else if (cql && (a==A::CopyStructure || a==A::CopyData || a==A::ExportSql)) {
            const auto schema=readCqlDataSchema(*db,connection,task.node,cancel);
            const auto details=readCatalogObjectDetails(*db,connection,schema.node,cancel);
            if (!details.error.isEmpty() || !details.warning.isEmpty() || details.sql.trimmed().isEmpty())
                fail(details.error.isEmpty() ? "未能读取完整 CQL 建表语句。"+details.warning : details.error);
            const bool dump=a==A::ExportSql;
            const bool data=a==A::CopyData || (dump && task.withData);
            if (data && std::any_of(schema.columns.cbegin(),schema.columns.cend(),[](const auto& column) {
                return column.type=="counter";
            })) fail("CQL 计数器的数据需要使用原生备份工具。");
            if (data && !schema.node.tableProperties.value("cqlStaticColumns").toStringList().isEmpty())
                fail("含静态字段的 CQL 表请使用原生备份工具保留分区静态值。");
            const auto ddl=cqlCopyDefinition(connection,schema.node,details.sql,dump ? QString{} : task.targetName);
            QSaveFile output(task.path);
            const auto write=[&](const QByteArray& bytes) {
                if (cancel->load()) fail("操作已停止。");
                if (output.write(bytes)!=bytes.size()) fail(output.errorString());
            };
            bool targetCreated=false, submitted=false;
            try {
                if (dump) {
                    if (task.path.isEmpty() || !output.open(QIODevice::WriteOnly)) fail(output.errorString());
                    write("-- CQL table definition and current data. Prepare the keyspace and user types before replay.\n");
                    write("-- Data export preserves current values; per-cell TTL and write times require a native backup.\n\n");
                    write((ddl+(ddl.endsWith(';') ? "\n\n" : ";\n\n")).toUtf8());
                } else {
                    submitted=true;
                    run(ddl);
                    submitted=false;
                    targetCreated=true;
                    destination.key.clear();
                    destination=readCqlDataSchema(*db,connection,destination,cancel).node;
                }
                if (data) {
                    const auto source=tableQualifiedName(connection,schema.node);
                    const auto target=tableQualifiedName(connection,dump ? schema.node : destination);
                    QByteArray cursor;
                    do {
                        if (cancel->load()) fail("操作已停止。");
                        const auto page=db->readCqlPage("SELECT JSON * FROM "+source+
                            (p.driver==K::ScyllaDb ? " BYPASS CACHE" : ""),{},cursor,
                            {250,32*1024*1024,1024*1024},cancel);
                        if (page.result.cancelled || cancel->load()) fail("操作已停止。");
                        if (!page.result.error.isEmpty()) fail(page.result.error);
                        if (page.result.truncated || page.result.cellTruncated ||
                            (!page.nextState.isEmpty() && page.nextState==cursor))
                            fail("CQL 数据页超出完整读取上限或游标失效。");
                        if (!dump) readCqlDataSchema(*db,connection,destination,cancel);
                        for (const auto& row:page.result.rows) {
                            const auto document=row.value(0).toString();
                            if (row.size()!=1 || !QJsonDocument::fromJson(document.toUtf8()).isObject())
                                fail("CQL 未返回完整的 JSON 行。");
                            const auto statement="INSERT INTO "+target+" JSON "+literal(document,connection.driver)+" DEFAULT UNSET";
                            if (dump) write((statement+";\n").toUtf8());
                            else {
                                submitted=true;
                                const auto applied=run(statement+" IF NOT EXISTS");
                                if (applied.columns.value(0)!="[applied]" || applied.rows.size()!=1 ||
                                    applied.rows.front().value(0).userType()!=QMetaType::Bool)
                                    fail("CQL 未返回明确的目标写入状态。");
                                submitted=false;
                                if (!applied.rows.front().value(0).toBool()) fail("目标表已出现相同主键，复制已停止。");
                            }
                            ++out.rows;
                        }
                        cursor=page.nextState;
                        if (backgroundProgress) backgroundProgress({out.rows,0,TaskUnit::Rows,"正在读取 CQL 数据"});
                    } while (!cursor.isEmpty());
                }
                const auto current=readCqlDataSchema(*db,connection,schema.node,cancel);
                if (current.columns!=schema.columns) fail("CQL 源表结构已变化。");
                if (dump && !output.commit()) fail(output.errorString());
                out.applied=true;
                out.report=dump ? QString("已保存 CQL 脚本，包含 %1 行数据。").arg(out.rows) :
                    QString("已复制为 %1，写入 %2 行。").arg(task.targetName).arg(out.rows);
            } catch (const std::exception& error) {
                out.error=QString::fromUtf8(error.what());
                out.cancelled=cancel->load();
                out.commitUnknown=submitted;
                out.partial=targetCreated || submitted;
                if (out.partial)
                    out.error=QString("请检查目标表 %1，已确认写入 %2 行。\n").arg(task.targetName).arg(out.rows)+out.error;
            }
        } else if (a==A::ReverseModel && (p.driver==K::Snowflake || p.driver==K::DatabricksSql || p.driver==K::BigQuery ||
            p.driver==K::ManticoreSearch || p.driver==K::Access || warehouse)) {
            const auto schema=readTableDefinition(*db,connection,task.node,cancel);
            QJsonArray columns,references,indexes;
            for (const auto& column:schema.columns)
                columns<<QJsonObject{{"name",column.name},{"type",column.type},{"pk",column.primaryKey},{"nullable",column.nullable}};
            for (const auto& object:schema.objects) {
                if (object.kind==TableObjectKind::ForeignKey)
                    references<<QJsonObject{{"table",(object.referenceDatabase.isEmpty() ? QString{} :
                        object.referenceDatabase+".")+object.referenceSchema+"."+object.referenceTable},
                        {"detail",object.columns.join(", ")+" → "+object.referenceColumns.join(", ")}};
                else if (object.kind==TableObjectKind::Index) indexes<<object.name;
            }
            out.document={{"table",tableQualifiedName(p,task.node)},{"columns",columns},{"references",references},{"indexes",indexes}};
            out.applied=true;
            out.report="已读取表的关系模型。";
        } else if ((a==A::CopyStructure || a==A::CopyData) && warehouse) {
            const auto from=tableQualifiedName(connection,task.node);
            const auto target=tableQualifiedName(connection,destination);
            irreversibleStarted=true;
            if (a==A::CopyStructure) run("CREATE TABLE "+target+" LIKE "+from);
            else out.rows=run("CREATE TABLE "+target+(spark ? " USING PARQUET" :
                impala ? " STORED AS PARQUET" : " STORED AS ORC")+
                " AS SELECT * FROM "+from).affectedRows;
            out.applied=true;
            out.report=a==A::CopyStructure ? QString("已复制表结构。") :
                QString("已将字段和数据复制到新 %1 表。").arg(spark || impala ? "Parquet" : "ORC");
        } else if ((a==A::CopyStructure || a==A::CopyData) && p.driver==K::DatabricksSql) {
            const auto source=readDatabricksObject(*db,connection,task.node,cancel);
            const auto native=source.tableProperties.value("provider").toString().toUpper();
            const auto from=tableQualifiedName(connection,source);
            const auto target=tableQualifiedName(connection,destination);
            if (a==A::CopyData && native!="DELTA") {
                irreversibleStarted=true;
                out.rows=run("CREATE TABLE "+target+" USING DELTA AS SELECT * FROM "+from).affectedRows;
            } else {
                irreversibleStarted=true;
                run("CREATE TABLE "+target+(a==A::CopyData ? " DEEP CLONE " : " LIKE ")+from);
            }
            out.applied=true;
            out.report="已复制为 "+task.targetName+"。";
        } else if ((a==A::CopyStructure || a==A::CopyData) && p.driver==K::Snowflake) {
            const auto source=readSnowflakeObject(*db,connection,task.node,cancel);
            const bool hybrid=source.tableProperties.value("snowflakeHybrid").toBool();
            const auto target=tableQualifiedName(connection,destination);
            QStringList fields;
            if (hybrid && a==A::CopyData) {
                const auto schema=readTableDefinition(*db,connection,source,cancel,false);
                for (const auto& column:schema.columns)
                    if (column.generatedExpression.isEmpty()) fields<<quoteIdentifier(column.name,p.driver);
                if (fields.isEmpty()) fail("没有可复制的 Snowflake 字段。");
            }
            irreversibleStarted=true;
            run(QString(hybrid ? "CREATE HYBRID TABLE " : "CREATE TABLE ")+target+
                (hybrid || a==A::CopyStructure ? " LIKE " : " CLONE ")+tableQualifiedName(connection,source));
            if (hybrid && a==A::CopyData) {
                created=true;
                destinationIdentity=queryEditTableIdentity(*db,destination,cancel,p.driver);
                if (destinationIdentity.isEmpty()) fail("无法确认刚创建的混合表身份。");
                begin();
                const auto list=fields.join(", ");
                out.rows=run("INSERT INTO "+target+" ("+list+") SELECT "+list+
                    " FROM "+tableQualifiedName(connection,source)).affectedRows;
                commit();
            }
            out.applied=true;
            out.report="已复制为 "+task.targetName+"。";
        } else if (p.driver==K::CnosDb && (a==A::CopyStructure || a==A::CopyData)) {
            const auto source=readCnosDbTable(*db,connection,task.node,cancel,false);
            if (source.engine!="TSKV") fail("只能复制 CnosDB 普通时序表");
            auto draft=source;
            draft.node=destination;
            irreversibleStarted=true;
            run(cnosDbTableChanges({},draft).front());
            if (a==A::CopyData) {
                QStringList fields;
                for (const auto& field:source.columns) fields<<cnosDbIdentifier(field.name);
                const auto projection=fields.join(", ");
                try { out.rows=run("INSERT INTO "+cnosDbName(destination)+" ("+projection+") SELECT "+
                    projection+" FROM "+cnosDbName(source.node)).affectedRows; }
                catch (const std::exception& error) { fail("目标表已创建，请检查复制结果。"+QString::fromUtf8(error.what())); }
            }
            out.applied=true;
            out.report="已复制为 "+task.targetName+"。";
        } else if (p.driver==K::IoTDb && (a==A::CopyStructure || a==A::CopyData)) {
            const auto source=readIoTDbTable(*db,connection,task.node,cancel,true);
            const auto destinationName=iotdbObjectName(connection,destination);
            irreversibleStarted=true;
            run(iotdbCopyTable(source,destination));
            if (a==A::CopyData) {
                QStringList columns;
                for (const auto& field:source.columns)
                    columns<<iotdbColumnName(connection,field);
                const auto projection=columns.join(", ");
                try { out.rows=run("INSERT INTO "+destinationName+" ("+projection+") SELECT "+projection+
                    " FROM "+iotdbObjectName(connection,source.node)).affectedRows; }
                catch (const std::exception& error) {
                    fail("目标表已创建，请核对复制结果。"+QString::fromUtf8(error.what()));
                }
            }
            out.applied=true;
            out.report="已复制为 "+task.targetName+"。";
        } else if (p.driver==K::Tdengine && (a==A::CopyStructure || a==A::CopyData)) {
            const auto source=readTdengineTable(*db,task.node,cancel,true);
            if (source.engine!="NORMAL_TABLE" && source.engine!="CHILD_TABLE" && source.engine!="SUPER_TABLE")
                fail("请选择 TDengine 物理表");
            if (a==A::CopyData && source.engine=="SUPER_TABLE") fail("超级表可复制结构。请选择子表复制采样数据");
            irreversibleStarted=true;
            run(tdengineCopyCreate(source,destination));
            if (a==A::CopyData) {
                QStringList columns;
                for (const auto& column:source.columns)
                    if (!tdengineTag(column)) columns<<tdengineIdentifier(column.name);
                const auto fields=columns.join(", ");
                out.rows=run("INSERT INTO "+tdengineName(destination)+" ("+fields+") SELECT "+fields+
                    " FROM "+tdengineName(source.node)).affectedRows;
            }
            out.applied=true;
            out.report="已复制为 "+task.targetName+"。";
        } else if(a==A::ReverseModel) {
            const bool analytical=hasAnalyticalJdbcWorkbench(p.driver);
            auto schema=readTableDefinition(*db,p,task.node,cancel,analytical);QJsonArray columns,refs,indexes;
            for(auto c:schema.columns)columns<<QJsonObject{{"name",c.name},{"type",c.type},{"pk",c.primaryKey},{"nullable",c.nullable}};
            QString refSql;
            if (analytical) {
                for (const auto& relation:schema.objects) {
                    if (relation.kind!=TableObjectKind::ForeignKey) continue;
                    const auto scope=relation.referenceSchema.isEmpty()?relation.referenceDatabase:relation.referenceSchema;
                    refs<<QJsonObject{{"table",(scope.isEmpty()?QString{}:scope+".")+relation.referenceTable},{"detail",relation.name}};
                }
            } else if(p.driver==K::SQLite)refSql="SELECT [table],[from]||' → '||[to] AS detail FROM pragma_foreign_key_list("+literal(task.node.object,p.driver)+", "+literal(task.node.schema.isEmpty()?"main":task.node.schema,p.driver)+")";
            else if (p.driver==K::KwDb) refSql="SELECT n.nspname||'.'||t.relname,c.condef FROM pg_constraint c "
                "JOIN pg_class t ON t.oid=c.confrelid JOIN pg_namespace n ON n.oid=t.relnamespace "
                "WHERE c.contype='f' AND c.conrelid=(SELECT descriptor_id FROM kwdb_internal.create_statements WHERE schema_name="+
                literal(task.node.schema,p.driver)+" AND descriptor_name="+literal(task.node.object,p.driver)+")";
            else if(quesail::usesNativePostgres(p.driver))refSql="SELECT n.nspname||'.'||t.relname,pg_get_constraintdef(c.oid) FROM pg_constraint c JOIN pg_class t ON t.oid=c.confrelid JOIN pg_namespace n ON n.oid=t.relnamespace WHERE c.contype='f' AND c.conrelid="+literal(p.driver==K::IvorySql ? ivorySqlCatalogRelationName(task.node) : tableQualifiedName(p,task.node),p.driver)+"::regclass";
            else if(mysql(p.driver))refSql="SELECT CONCAT(referenced_table_schema,'.',referenced_table_name),CONCAT(column_name,' → ',referenced_column_name) FROM information_schema.key_column_usage WHERE table_schema="+literal(task.node.database,p.driver)+" AND table_name="+literal(task.node.object,p.driver)+" AND referenced_table_name IS NOT NULL";
            else if(p.driver==K::SQLServer)refSql="SELECT OBJECT_SCHEMA_NAME(referenced_object_id)+'.'+OBJECT_NAME(referenced_object_id),name FROM sys.foreign_keys WHERE parent_object_id=OBJECT_ID("+literal(tableQualifiedName(p,task.node),p.driver)+")";
            else if(p.driver==K::Db2)refSql="SELECT REFTABSCHEMA||'.'||REFTABNAME,CONSTNAME FROM SYSCAT.REFERENCES WHERE TABSCHEMA="+
                literal(task.node.schema,p.driver)+" AND TABNAME="+literal(task.node.object,p.driver)+" ORDER BY CONSTNAME";
            else if (isH2Family(p.driver)) refSql="SELECT fk.TABLE_SCHEMA||'.'||fk.TABLE_NAME,r.CONSTRAINT_NAME "
                "FROM INFORMATION_SCHEMA.REFERENTIAL_CONSTRAINTS r JOIN INFORMATION_SCHEMA.TABLE_CONSTRAINTS k "
                "ON k.CONSTRAINT_SCHEMA=r.UNIQUE_CONSTRAINT_SCHEMA AND k.CONSTRAINT_NAME=r.UNIQUE_CONSTRAINT_NAME "
                "JOIN INFORMATION_SCHEMA.TABLE_CONSTRAINTS fk ON fk.CONSTRAINT_SCHEMA=r.CONSTRAINT_SCHEMA "
                "AND fk.CONSTRAINT_NAME=r.CONSTRAINT_NAME WHERE k.TABLE_SCHEMA="+literal(task.node.schema,p.driver)+
                " AND k.TABLE_NAME="+literal(task.node.object,p.driver);
            else if (!cql && !isTrinoFamily(p.driver) && p.driver!=K::Dremio && p.driver!=K::QuestDb && !isStreamingSql(p.driver) && p.driver!=K::Tdengine && p.driver!=K::Ignite3 && p.driver!=K::Ignite2) refSql="SELECT r.owner||'.'||r.table_name,f.constraint_name FROM all_constraints f JOIN all_constraints r ON r.owner=f.r_owner AND r.constraint_name=f.r_constraint_name WHERE f.constraint_type='R' AND f.owner="+literal(task.node.schema,p.driver)+" AND f.table_name="+literal(task.node.object,p.driver);
            if (p.driver==K::Tdengine && schema.engine=="CHILD_TABLE")
                refs<<QJsonObject{{"table",schema.node.database+'.'+schema.node.tableProperties.value("tdengineStable").toString()},
                                  {"detail","继承超级表字段和标签"}};
            if (!refSql.isEmpty()) for(auto row:run(refSql).rows)refs<<QJsonObject{{"table",row[0].toString()},{"detail",row[1].toString()}};
            auto folder=task.node;folder.kind="indexes";auto catalog=loadCatalog(*db,p,folder,cancel);if(!catalog.error.isEmpty() || catalog.truncated)fail("索引元数据未完整读取："+catalog.error);for(auto n:catalog.nodes)indexes<<n.name;
            out.document={{"table",tableQualifiedName(p,task.node)},{"columns",columns},{"references",refs},{"indexes",indexes}};out.applied=true;out.report="已读取表结构、索引及外键关系。";
        } else if (a == A::GenerateData) {
            const bool kwdbSeries=p.driver==K::KwDb && kwdbTimeSeries(readKwDbTable(*db,connection,task.node,cancel,false).node);
            QString gbaseIdentity;
            QString phoenixIdentity;
            if (p.driver==K::Phoenix && !task.generation.preview) {
                phoenixIdentity=phoenixWritableTableId(*db,task.node,cancel);
                if (phoenixIdentity.isEmpty())
                    fail("Phoenix 数据生成需要已启用 Omid 的可写基表。");
            }
            if (p.driver==K::GBase8a && !task.generation.preview) {
                gbaseIdentity=gbaseWritableTableId(*db,task.node,cancel,false);
                if (gbaseIdentity.isEmpty() || !gbaseStandardTransactions(*db,cancel))
                    fail("生成测试数据需要开启标准事务的 GBase 8a EXPRESS 表。");
            }
            if (!task.generation.preview && p.driver==K::Dremio && !dremioIcebergTable(*db,task.node,cancel))
                fail("测试数据写入需要可写 Iceberg 表。");
            if (!task.generation.preview && !isTrinoFamily(p.driver) && p.driver!=K::Dremio && p.driver!=K::DatabricksSql && p.driver!=K::CnosDb && p.driver!=K::IoTDb && p.driver!=K::Tdengine &&
                !singleRequestTransport && !warehouse && !cql && !kwdbSeries && p.driver!=K::RisingWave) {
                if (p.driver == K::SQLite) {
                    run("BEGIN IMMEDIATE");
                    transaction = true;
                } else {
                    if (mysql(p.driver) && p.driver != K::TdSql) {
                        run("SET SESSION foreign_key_checks = 1");
                        run("SET SESSION time_zone = '+00:00'");
                    }
                    if (usesStandardMySqlDialect(p.driver) || p.driver == K::MariaDB)
                        run("SET SESSION sql_mode = IF(FIND_IN_SET('STRICT_ALL_TABLES', @@sql_mode),"
                            "@@sql_mode, CONCAT_WS(',', NULLIF(@@sql_mode,''), 'STRICT_ALL_TABLES'))");
                    if (p.driver == K::MariaDB) run("SET SESSION check_constraint_checks = 1");
                    begin();
                }
            }
            if (!phoenixIdentity.isEmpty() && phoenixIdentity!=phoenixWritableTableId(*db,task.node,cancel))
                fail("Phoenix 目标表已变化，请刷新后再生成测试数据。");
            if (!gbaseIdentity.isEmpty() && gbaseIdentity!=gbaseWritableTableId(*db,task.node,cancel,false))
                fail("GBase 8a 目标表已变化，请刷新后再生成测试数据。");
            if (p.driver==K::Exasol && !task.generation.preview &&
                exasolWritableTableId(*db,task.node,cancel,false).isEmpty())
                fail("请选择可写的 Exasol 本地用户表。");
            if (p.driver==K::Teradata && !task.generation.preview) {
                run(teradataWriteLockSql(tableQualifiedName(p,task.node)));
                if (teradataWritableTableId(*db,task.node,cancel,false).isEmpty())
                    fail("请选择可写的 Teradata 普通用户表。");
            }
            if (p.driver==K::Vertica && !task.generation.preview) {
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+" IN EXCLUSIVE MODE NOWAIT");
                if (verticaWritableTableId(*db,task.node,cancel,false).isEmpty())
                    fail("请选择可写的 Vertica 普通用户表。");
            }
            if (backgroundProgress) backgroundProgress({0, 0, TaskUnit::Rows, "正在校验字段规则与外键"});
            generation::generateTable(*db, p, task, cancel, out, [&](qint64 done, qint64 total) {
                if (progress) progress(done, total);
                if (backgroundProgress)
                    backgroundProgress({done, total, TaskUnit::Rows,
                                        done == total && p.driver!=K::IoTDb && p.driver!=K::Tdengine ? "正在提交事务" : "正在生成并写入"});
            }, literal, p.driver==K::DatabricksSql ? std::function<void()>(begin) :
                p.driver==K::RisingWave ? std::function<void()>([&] {
                    run("SET RW_IMPLICIT_FLUSH = true");
                    irreversibleStarted=true;
                }) :
                warehouse || singleRequestTransport || isTrinoFamily(p.driver) || p.driver==K::Dremio ? std::function<void()>([&] { irreversibleStarted=true; }) : std::function<void()>{});
            if (cql || p.driver==K::Tdengine || p.driver==K::IoTDb || p.driver==K::CnosDb ||
                kwdbSeries) return out;
            if (!task.generation.preview) {
                if (cancel->load()) fail("操作已停止");
                if (p.driver!=K::RisingWave) commit();
                out.applied = true;
                out.report = QString("已生成并写入 %1 行。").arg(out.rows);
            }
        } else if (isInterSystems(p.driver) && (a==A::CopyStructure || a==A::CopyData)) {
            const auto source=readInterSystemsTable(*db,connection,task.node,cancel,true);
            if (destination.object.compare(source.node.object,Qt::CaseInsensitive)==0)
                fail("请为副本输入新表名。");
            auto copy=source;
            // CREATE TABLE builds the internal data index for the new class.
            copy.objects.erase(std::remove_if(copy.objects.begin(),copy.objects.end(),[](const auto& object) {
                return object.kind==TableObjectKind::Index && object.name=="%%DDLBEIndex";
            }),copy.objects.end());
            for (auto& object:copy.objects)
                if (object.kind==TableObjectKind::ForeignKey && object.referenceTable==source.node.object &&
                    (object.referenceSchema.isEmpty() || object.referenceSchema==source.node.schema))
                    object.referenceTable=destination.object;
            QStringList fields;
            for (const auto& field:source.columns) {
                if (!interSystemsScalar(field) || !field.protectedReason.isEmpty() || field.autoIncrement)
                    fail("投影列、对象列或 IDENTITY 请通过类结构导出后复制。");
                fields<<quoteIdentifier(field.name,p.driver);
            }
            destination.key.clear();
            auto destinationDraft=copy;
            destinationDraft.node=destination;
            const auto creates=interSystemsTableChanges(connection,{},destinationDraft);
            if (creates.isEmpty()) fail("未读取可复制的表定义。");
            for (const auto& index:copy.objects)
                if (!index.protectedReason.isEmpty()) fail(index.protectedReason);
            irreversibleStarted=true;
            run(creates.front());
            created=true;
            destinationIdentity=readInterSystemsTable(*db,connection,destination,cancel,false).node.key;
            const auto target=tableQualifiedName(connection,destination);
            if (a==A::CopyData) {
                begin();
                run("LOCK TABLE "+target+" IN EXCLUSIVE MODE WAIT 5");
                if (readInterSystemsTable(*db,connection,destination,cancel,false).node.key!=destinationIdentity)
                    fail("新表身份已变化，请刷新后核对。");
                out.rows=run("INSERT INTO "+target+" ("+fields.join(", ")+") SELECT "+fields.join(", ")+
                    " FROM "+tableQualifiedName(connection,source.node)).affectedRows;
                commit();
            }
            for (int index=1;index<creates.size();++index) run(creates[index]);
            out.applied=true;
            out.report=QString("已复制表，包含 %1 行。").arg(out.rows);
        } else if (isStreamingSql(p.driver) && (a==A::CopyStructure || a==A::CopyData)) {
            const bool rising=p.driver==K::RisingWave;
            const auto source=readTableDefinition(*db,connection,task.node,cancel,true);
            static const QRegularExpression connector(R"(\bconnector['"]?\s*=|\bFROM\s+SOURCE\b)",
                                                       QRegularExpression::CaseInsensitiveOption);
            if (rising && connector.match(source.rawSql).hasMatch())
                fail("连接器表需在 SQL 工作区配置独立上游后复制。");
            const auto target=tableQualifiedName(connection,destination);
            QStringList fields;
            for (const auto& field : source.columns)
                if (field.generatedExpression.isEmpty()) fields<<quoteIdentifier(field.name,p.driver);
            if (fields.isEmpty()) fail("没有可复制的普通字段。");
            irreversibleStarted=true;
            run(rising ? risingWaveQualifiedDefinition(source.node,source.rawSql,destination.object) :
                materializeCopyTableSql(source.node,source.rawSql,destination));
            created=true;
            destination.key.clear();
            destinationIdentity=readTableDefinition(*db,connection,destination,cancel,false).node.key;
            if (a==A::CopyData) {
                if (rising) run("SET RW_IMPLICIT_FLUSH = true");
                out.rows=run("INSERT INTO "+target+" ("+fields.join(", ")+") SELECT "+
                    fields.join(", ")+" FROM "+tableQualifiedName(connection,source.node)).affectedRows;
            }
            for (const auto& index : source.objects) {
                const auto hash=QCryptographicHash::hash((source.node.schema+"/"+destination.object+"/"+index.name).toUtf8(),
                    QCryptographicHash::Sha256).toHex().left(20);
                const auto indexName="quesail_idx_"+QString::fromLatin1(hash);
                run(rising ? risingWaveIndexDefinition(index.sql,source.node,destination,indexName) :
                    materializeCopyIndexSql(source.node,index.sql,destination,indexName));
            }
            if (!source.comment.isEmpty()) run("COMMENT ON TABLE "+target+" IS "+literal(source.comment,p.driver));
            for (const auto& field : source.columns)
                if (!field.comment.isEmpty())
                    run("COMMENT ON COLUMN "+target+"."+quoteIdentifier(field.name,p.driver)+" IS "+literal(field.comment,p.driver));
            out.applied=true;
            out.report=QString("已创建独立表并复制 %1 行。").arg(out.rows);
        } else if (isSpanner(p.driver) && (a==A::CopyStructure || a==A::CopyData)) {
            const auto originals=spannerTableDdl(*db,p,task.node,cancel);
            const auto ddl=spannerTableCopySql(p,task.node,destination,originals);
            QStringList fields;
            if (a==A::CopyData) {
                const auto definition=readSpannerTable(*db,p,task.node,cancel,false);
                for (const auto& column : definition.columns)
                    if (column.generatedExpression.isEmpty()) fields<<quoteIdentifier(column.name,p.driver);
                if (fields.isEmpty()) fail("没有可复制的 Spanner 表字段。");
            }
            irreversibleStarted=true;
            for (const auto& statement : ddl) {
                run(statement);
                created=true;
            }
            if (a==A::CopyData) {
                const auto columns=fields.join(", ");
                begin();
                out.rows=run("INSERT INTO "+spannerObjectName(p,destination)+" ("+columns+") SELECT "+
                    columns+" FROM "+spannerObjectName(p,task.node)).affectedRows;
                commit();
            }
            out.applied=true;
            out.report="已复制为 "+task.targetName+QString("，复制 %1 行。").arg(out.rows);
        } else if (p.driver==K::KwDb && (a==A::CopyStructure || a==A::CopyData)) {
            const auto source=readKwDbTable(*db,connection,task.node,cancel,true);
            if (!source.exists || isSystemCatalogNode(p.driver,source.node))
                fail("请选择可复制的 KWDB 用户表。");
            const auto target=kwdbQualifiedName(destination);
            const bool timeSeries=kwdbTimeSeries(source.node);
            if (timeSeries) irreversibleStarted=true;
            else begin();
            run(kwdbCopyTableSql(source,destination));
            created = timeSeries;
            if (a==A::CopyData) {
                QStringList fields;
                for (const auto& column:source.columns)
                    if (column.generatedExpression.isEmpty()) fields<<quoteIdentifier(column.name,p.driver);
                if (fields.isEmpty()) fail("没有可复制的普通字段。");
                out.rows=run("INSERT INTO "+target+" ("+fields.join(", ")+") SELECT "+
                    fields.join(", ")+" FROM "+kwdbQualifiedName(source.node)).affectedRows;
            }
            if (!timeSeries) commit();
            out.applied=true;
            out.report="已复制为 "+task.targetName+QString("，复制 %1 行。").arg(out.rows);
        } else if (p.driver==K::QuestDb && (a==A::CopyStructure || a==A::CopyData)) {
            const auto source = readQuestDbTable(*db,task.node,cancel,true);
            const auto restoreDedup = questDbDedupRestoreSql(source,destination);
            const auto targetName = questDbName(destination);
            irreversibleStarted = true;
            run("CREATE TABLE " + targetName + " (LIKE " + questDbName(task.node) + ')');
            created = true;
            if (a==A::CopyData) {
                if (!restoreDedup.isEmpty()) run("ALTER TABLE " + targetName + " DEDUP DISABLE");
                out.rows = run("INSERT INTO " + targetName + " SELECT * FROM " + questDbName(task.node)).affectedRows;
                if (!restoreDedup.isEmpty()) run(restoreDedup);
            }
            out.applied = true;
            out.report = "已复制为 " + task.targetName + QString("，复制 %1 行。").arg(out.rows);
        } else if (p.driver==K::Derby && (a==A::CopyStructure || a==A::CopyData)) {
            begin();
            const auto raw=sql.toUtf8();
            for (const auto& part:sql::splitStatements({raw.constData(),size_t(raw.size())},scriptDialect(p.driver)))
                out.rows=run(QString::fromUtf8(raw.mid(part.begin,part.end-part.begin))).affectedRows;
            out.report="已复制表的列。请按目标表用途配置约束、索引和触发器。";
        }else if(a==A::CopyStructure || a==A::CopyData) {
            if (p.driver==K::SapHana && a==A::CopyData) {
                const auto schema=readHanaTable(*db,p,task.node,cancel,false);
                if (std::any_of(schema.columns.cbegin(),schema.columns.cend(),[](const auto& column) {
                    return !column.protectedReason.isEmpty();
                })) fail("此表的标识或生成字段需使用原生导出复制现有值。");
            }
            if (p.driver==K::Db2) {
                begin();
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+" IN SHARE MODE");
            }
            if ((copiesCatalogTable(p.driver) || p.driver==K::SapHana) && queryEditTableIdentity(*db, task.node, cancel, p.driver).isEmpty())
                fail("仅可复制普通用户表。");
            if(p.driver==K::SQLite || p.driver==K::DuckDb || usesPostgresJdbcBindings(p.driver) ||
               (quesail::usesNativePostgres(p.driver) && p.driver!=K::YugabyteDb))begin();
            if (usesPostgresJdbcBindings(p.driver) || usesGaussWireCatalog(p.driver)) {
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+" IN ACCESS SHARE MODE");
                if (queryEditTableIdentity(*db,task.node,cancel,p.driver).isEmpty())
                    fail("仅复制独立的普通用户表。分区或继承结构请使用原生 SQL 转储。");
            }
            QStringList foreignKeys;
            if (p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::HighGo || usesPostgresCoordinator(p.driver))
                run("LOCK TABLE ONLY "+tableQualifiedName(p,task.node)+" IN ACCESS SHARE MODE");
            const auto scripts=(p.driver==K::YugabyteDb || p.driver==K::PolarDbPostgres ||
                p.driver==K::IvorySql || p.driver==K::HighGo || usesPostgresCoordinator(p.driver) || usesRenamedPostgresCatalog(p.driver))
                ? pgwireCopyDefinition(*db,p,task.node,destination,cancel,foreignKeys)
                : definition(*db,p,task.node,cancel,task.targetName);
            if (usesGaussCatalog(p.driver)) {
                auto structure=readTableDefinition(*db,p,task.node,cancel);
                structure.node=destination;
                structure.objects.erase(std::remove_if(structure.objects.begin(),structure.objects.end(),[](const auto& object) {
                    return object.kind!=TableObjectKind::ForeignKey;
                }),structure.objects.end());
                for (auto& object:structure.objects)
                    if (object.referenceTable==task.node.object && (object.referenceSchema.isEmpty() ||
                        object.referenceSchema==task.node.schema)) object.referenceTable=destination.object;
                foreignKeys=tableObjectCreates(p,{},structure);
            }
            for (const auto& ddl : scripts) {
                if (!transaction) irreversibleStarted = true;
                run(ddl);
                const bool firstStatement = !created;
                created = true;
                if (firstStatement && guardedCopy)
                    try {
                        destinationIdentity = queryEditTableIdentity(*db, destination, cancel, p.driver);
                    } catch (const std::exception&) {
                        // A restricted TDSQL account may copy tables but cannot read physical IDs.
                        if (p.driver != K::TdSql || cancel->load()) throw;
                    }
            }
            if(a==A::CopyData) {
                if (tiDb) run("SET SESSION allow_auto_random_explicit_insert=1");
                if (guardedCopy) begin();
                auto schema=readTableDefinition(*db,p,task.node,cancel,false);QStringList columns;
                if(p.driver==K::Doltgres) {
                    for (const auto& column:schema.columns) columns<<quoteIdentifier(column.name,p.driver);
                } else if(quesail::usesNativePostgres(p.driver) || (usesRenamedPostgresCatalog(p.driver))) {
                    const PostgresCatalogNames names(p.driver);
                    const auto fields=run("SELECT a.attname FROM "+names.object("attribute")+" a "
                        "WHERE a.attrelid="+literal(p.driver==K::IvorySql ? ivorySqlCatalogRelationName(task.node) : tableQualifiedName(p,task.node),p.driver)+"::regclass "
                        "AND a.attnum>0 AND NOT a.attisdropped AND COALESCE(to_jsonb(a)->>'attgenerated','')='' "
                        "ORDER BY a.attnum");
                    for (const auto& row:fields.rows) columns << quoteIdentifier(row.value(0).toString(),p.driver);
                }else if(mysql(p.driver)){
                    auto r=run("SELECT column_name FROM information_schema.columns WHERE table_schema="+literal(task.node.database,p.driver)+" AND table_name="+literal(task.node.object,p.driver)+" AND extra NOT LIKE '%VIRTUAL GENERATED%' AND extra NOT LIKE '%STORED GENERATED%' ORDER BY ordinal_position");for(auto row:r.rows)columns<<quoteIdentifier(row[0].toString(),p.driver);
                }else for(const auto& c:schema.columns)if(c.protectedReason.isEmpty() && c.generatedExpression.isEmpty())columns<<quoteIdentifier(c.name,p.driver);
                if(columns.isEmpty())fail("未读取到可复制字段");
                auto insert="INSERT INTO "+tableQualifiedName(p,destination)+" ("+columns.join(", ")+")"+((quesail::usesNativePostgres(p.driver) || (usesRenamedPostgresCatalog(p.driver))) && p.driver!=K::CockroachDb && p.driver!=K::Doltgres && !usesGaussCatalog(p.driver)?" OVERRIDING SYSTEM VALUE":"")+" SELECT "+columns.join(", ")+" FROM "+tableQualifiedName(p,task.node);out.rows=run(insert).affectedRows;
                if (usesGaussCatalog(p.driver) && out.rows>0) {
                    const auto sequences=run("SELECT a.attname,n.nspname,c.relname FROM pg_depend d "
                        "JOIN pg_class c ON c.oid=d.objid JOIN pg_namespace n ON n.oid=c.relnamespace "
                        "JOIN pg_attribute a ON a.attrelid=d.refobjid AND a.attnum=d.refobjsubid "
                        "WHERE d.classid='pg_class'::regclass AND d.refclassid='pg_class'::regclass "
                        "AND d.deptype IN ('a','i') AND c.relkind IN ('S','s','L','z','Z') "
                        "AND d.refobjid="+literal(tableQualifiedName(p,destination),p.driver)+"::regclass");
                    for (const auto& row:sequences.rows) {
                        const auto column=quoteIdentifier(row.value(0).toString(),p.driver);
                        const auto sequence=quoteIdentifier(row.value(1).toString(),p.driver)+'.'+
                            quoteIdentifier(row.value(2).toString(),p.driver);
                        const auto info=run("SELECT increment_by FROM "+sequence);
                        if (info.rows.size()!=1 || !info.rows.front().value(0).toLongLong())
                            fail("无法读取复制表的序列步长。");
                        const auto aggregate=info.rows.front().value(0).toLongLong()>0 ? "MAX" : "MIN";
                        run("SELECT setval("+literal(sequence,p.driver)+"::regclass, "+aggregate+
                            "("+column+"), true) FROM "+tableQualifiedName(p,destination)+
                            " HAVING COUNT("+column+")>0");
                    }
                }
                if((quesail::usesNativePostgres(p.driver) || (usesRenamedPostgresCatalog(p.driver))) && !usesGaussCatalog(p.driver) && p.driver!=K::Doltgres && out.rows>0) {
                    auto identity=run("SELECT column_name FROM information_schema.columns WHERE table_schema="+literal(destination.schema,p.driver)+" AND table_name="+literal(destination.object,p.driver)+" AND is_identity='YES'");
                    for(auto row:identity.rows){auto column=row[0].toString();const PostgresCatalogNames names(p.driver);auto seq=names.object("get_serial_sequence")+"("+literal(p.driver==K::IvorySql ? ivorySqlCatalogRelationName(destination) : tableQualifiedName(p,destination),p.driver)+", "+literal(column,p.driver)+")";run("SELECT setval("+seq+", (SELECT CASE WHEN (SELECT seqincrement FROM "+names.object("sequence")+" WHERE seqrelid=("+seq+")::regclass)>0 THEN MAX("+quoteIdentifier(column,p.driver)+") ELSE MIN("+quoteIdentifier(column,p.driver)+") END FROM "+tableQualifiedName(p,destination)+"), true)");}
                }
            }
            if (p.driver==K::YugabyteDb) commit();
            for (const auto& statement:foreignKeys) run(statement);
            commit();
            out.applied=true;out.report="已复制为 "+task.targetName+QString("，复制 %1 行。").arg(out.rows);
        } else if (p.driver==K::Db2 && a==A::ExportSql && !task.withData) {
            if (task.path.isEmpty()) fail("请选择输出文件。");
            const auto ddl = db->readDb2TableDdl(task.node.schema,task.node.object,cancel);
            if (ddl.trimmed().isEmpty() || ddl.contains(QChar(0))) fail("Db2 未返回可导出的完整定义。");
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            const auto script = QString("-- IBM Db2 LUW table definition. Run with db2 -td@ -vf in the target database.\n"
                "-- Prepare the target schema, table spaces and referenced objects before replay.\n\n") + ddl;
            const auto data = script.toUtf8();
            if (output.write(data)!=data.size()) fail(output.errorString());
            if (cancel->load()) fail("导出已停止。");
            if (!output.commit()) fail(output.errorString());
            out.applied = true;
            out.report = "已保存 Db2 原生表定义。";
        } else if (warehouse && (a==A::ExportCsv || a==A::ExportSql)) {
            if (task.path.isEmpty()) fail("请选择输出文件。");
            const auto table=readTableDefinition(*db,connection,task.node,cancel,true);
            const auto qualified=tableQualifiedName(connection,table.node);
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            const auto write=[&](const QByteArray& bytes) {
                if (cancel->load()) fail("导出已停止。");
                if (bytes.size()!=output.write(bytes)) fail(output.errorString());
            };
            if (a==A::ExportSql) {
                auto ddl=table.rawSql.trimmed();
                if (!ddl.endsWith(';')) ddl+=';';
                const auto space=spark ? sparkNamespaceSql(connection,table.node) :
                    quoteIdentifier(impala ? table.node.database : table.node.schema,p.driver);
                write(("USE "+space+";\n"+ddl+"\n").toUtf8());
            }
            if (a==A::ExportCsv || task.withData) {
                if (!spark && !impala && a==A::ExportSql && !table.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty())
                    fail("请使用 Hive 原生分区导出保存分区表 SQL 数据。");
                QStringList fields;
                QByteArray heading;
                for (const auto& column:table.columns) {
                    fields<<quoteIdentifier(column.name,p.driver);
                    if (!heading.isEmpty()) heading+=',';
                    heading+=csvValue(column.name);
                }
                if (fields.isEmpty()) fail("没有可导出的 Hive 字段。");
                const auto data=db->execute("SELECT "+fields.join(", ")+" FROM "+qualified,
                    {100000,40*1024*1024,1024*1024},cancel);
                if (!data.error.isEmpty()) fail(data.error);
                if (data.cancelled || cancel->load()) fail("导出已停止。");
                if (data.truncated || data.cellTruncated) fail("Hive 结果超出完整导出的读取上限。");
                if (a==A::ExportCsv) write(heading+"\r\n");
                for (const auto& row:data.rows) {
                    if (row.size()!=table.columns.size()) fail("Hive 导出字段数量与表定义不一致。");
                    if (a==A::ExportCsv) {
                        QByteArray line;
                        for (int i=0;i<row.size();++i) {
                            if (i) line+=',';
                            line+=csvValue(row[i]);
                        }
                        write(line+"\r\n");
                    } else {
                        QStringList values;
                        for (int i=0;i<row.size();++i) values<<warehouseValueSql(row[i],table.columns[i]);
                        write(("INSERT INTO "+qualified+" ("+fields.join(", ")+") SELECT "+values.join(", ")+";\n").toUtf8());
                    }
                    ++out.rows;
                }
            }
            if (cancel->load()) fail("导出已停止。");
            if (!output.commit()) fail(output.errorString());
            out.applied=true;
            out.report=QString("已保存导出文件，包含 %1 行。").arg(out.rows);
        } else if (p.driver==K::DatabricksSql && (a==A::ExportCsv || a==A::ExportSql)) {
            if (task.path.isEmpty()) fail("请选择输出文件。");
            const auto table=readDatabricksTable(*db,connection,task.node,cancel,false);
            const auto qualified=tableQualifiedName(connection,table.node);
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            const auto write=[&](const QByteArray& bytes) {
                if (cancel->load()) fail("操作已停止。");
                if (bytes.size()!=output.write(bytes)) fail(output.errorString());
            };
            if (a==A::ExportSql) {
                auto ddl=table.rawSql.trimmed();
                if (!ddl.endsWith(';')) ddl+=';';
                write(("USE CATALOG "+quoteIdentifier(table.node.database,p.driver)+";\nUSE SCHEMA "+
                    quoteIdentifier(table.node.schema,p.driver)+";\n"+ddl+"\n").toUtf8());
            }
            if (a==A::ExportCsv || task.withData) {
                QStringList fields,names,types;
                for (const auto& column:table.columns) {
                    if (a==A::ExportSql && !column.protectedReason.isEmpty()) continue;
                    const auto id=quoteIdentifier(column.name,p.driver);
                    fields<<(column.type.contains('<') ? "to_json("+id+") AS "+id : id);
                    names<<column.name;
                    types<<column.type;
                }
                if (fields.isEmpty()) fail("没有可导出的字段。");
                if (a==A::ExportCsv) {
                    QByteArray header;
                    for (const auto& name:names) { if (!header.isEmpty()) header+=','; header+=csvValue(name); }
                    write(header+"\r\n");
                }
                QString snapshot=qualified;
                const bool delta=table.engine=="DELTA";
                if (delta) {
                    const auto history=run("DESCRIBE HISTORY "+qualified+" LIMIT 1");
                    bool valid=false;
                    const auto version=history.rows.value(0).value(history.columns.indexOf("version")).toLongLong(&valid);
                    if (!valid || version<0) fail("无法取得 Delta 表版本。");
                    snapshot+=" VERSION AS OF "+QString::number(version);
                }
                constexpr int batch=250;
                for (;;) {
                    auto sql="SELECT "+fields.join(", ")+" FROM "+snapshot;
                    if (delta) sql+=QString(" ORDER BY to_json(struct(*)) LIMIT %1 OFFSET %2").arg(batch).arg(out.rows);
                    auto chunk=checked(*db,sql,cancel,{delta ? batch : 100000,32*1024*1024,1024*1024});
                    if (chunk.columns!=names || chunk.truncated || chunk.cellTruncated)
                        fail("Databricks 导出超出完整读取上限。");
                    if (a==A::ExportSql) {
                        chunk.columnTypes=types;
                        write(exportInsertRows(chunk,p.driver,table.node.schema,table.node.object,cancel,false,table.node.database));
                    } else {
                        for (const auto& row:chunk.rows) {
                            QByteArray line;
                            for (int i=0;i<row.size();++i) { if (i) line+=','; line+=csvValue(row[i]); }
                            write(line+"\r\n");
                        }
                    }
                    out.rows+=chunk.rows.size();
                    if (backgroundProgress) backgroundProgress({out.rows,0,TaskUnit::Rows,"正在导出数据"});
                    if (!delta || chunk.rows.size()<batch) break;
                }
            }
            if (cancel->load()) fail("操作已停止。");
            if (!output.commit()) fail(output.errorString());
            out.applied=true;
            out.report=QString("已保存 Databricks 导出文件，包含 %1 行。").arg(out.rows);
        } else if (p.driver==K::Snowflake && (a==A::ExportCsv || a==A::ExportSql)) {
            if (task.path.isEmpty()) fail("请选择输出文件。");
            const auto table=readTableDefinition(*db,connection,task.node,cancel,false);
            QSaveFile output(task.path);
            if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
            const auto write=[&](const QByteArray& bytes) {
                if (cancel->load()) fail("操作已停止");
                if (output.write(bytes)!=bytes.size()) fail(output.errorString());
            };
            if (a==A::ExportSql) {
                auto ddl=definition(*db,connection,table.node,cancel).front().trimmed();
                if (!ddl.endsWith(';')) ddl+=';';
                write((ddl+'\n').toUtf8());
            }
            if (a==A::ExportCsv || task.withData) {
                QStringList names,fields;
                for (const auto& column:table.columns) {
                    if (a==A::ExportSql && !column.generatedExpression.isEmpty()) continue;
                    names<<column.name;
                    fields<<quoteIdentifier(column.name,p.driver);
                }
                if (fields.isEmpty()) fail("没有可导出的字段。");
                const auto list=fields.join(", ");
                auto ordinal=QString("__QUESAIL_EXPORT_ROW");
                while (names.contains(ordinal,Qt::CaseInsensitive)) ordinal+='_';
                ordinal=quoteIdentifier(ordinal,p.driver);
                const auto snapshot=checked(*db,"SELECT "+list+",ROW_NUMBER() OVER (ORDER BY 1) AS "+ordinal+
                    " FROM "+tableQualifiedName(connection,table.node),cancel,{1,4*1024*1024,1024*1024});
                if (snapshot.columns.size()!=names.size()+1) fail("Snowflake 快照字段已变化。");
                const auto queryId=run("SELECT LAST_QUERY_ID()").rows.value(0).value(0).toString();
                if (queryId.isEmpty()) fail("未取得 Snowflake 完整结果的查询 ID。");
                const auto scan="SELECT "+list+" FROM TABLE(RESULT_SCAN("+snowflakeLiteral(queryId)+
                    ")) WHERE "+ordinal+">";
                if (a==A::ExportCsv) {
                    QByteArray header;
                    for (const auto& name:names) { if (!header.isEmpty()) header+=','; header+=csvValue(name); }
                    write(header+"\r\n");
                }
                constexpr int chunkSize=250;
                for (;;) {
                    auto chunk=checked(*db,scan+QString::number(out.rows)+" ORDER BY "+ordinal+" LIMIT "+
                        QString::number(chunkSize),cancel,{chunkSize,16*1024*1024,1024*1024});
                    if (chunk.columns!=names || chunk.truncated || chunk.cellTruncated)
                        fail("Snowflake 导出结果不完整。");
                    if (chunk.rows.isEmpty()) break;
                    if (a==A::ExportCsv) {
                        for (const auto& row:chunk.rows) {
                            QByteArray line;
                            for (int i=0;i<row.size();++i) { if (i>0) line+=','; line+=csvValue(row[i]); }
                            write(line+"\r\n");
                        }
                    } else {
                        write(exportInsertRows(chunk,p.driver,table.node.schema,table.node.object,cancel,false,table.node.database));
                    }
                    out.rows+=chunk.rows.size();
                    if (backgroundProgress) backgroundProgress({out.rows,0,TaskUnit::Rows,"正在导出快照"});
                    if (chunk.rows.size()<chunkSize) break;
                }
            }
            if (cancel->load() || !output.commit()) fail(cancel->load() ? QString("操作已停止") : output.errorString());
            out.applied=true;
            out.report=QString("已保存 Snowflake 导出文件，包含 %1 行。").arg(out.rows);
        } else if(a==A::ExportCsv || a==A::ExportSql || a==A::Dictionary) {
            if(task.path.isEmpty())fail("请选择输出文件");
            protectSourceFile(p, task.path);
            if (backgroundProgress) backgroundProgress({0, 0, TaskUnit::Rows, "正在读取表定义"});
            QSaveFile output(task.path);if(!output.open(QIODevice::WriteOnly))fail(output.errorString());auto write=[&](const QByteArray& bytes){if(cancel->load())fail("操作已停止");if(output.write(bytes)!=bytes.size())fail(output.errorString());};
            if (isInterSystems(p.driver) && (a==A::ExportCsv || (a==A::ExportSql && task.withData)))
                begin();
            if (p.driver==K::Materialize) {
                // Establish the timestamp on the selected relation and its schema.
                if (a==A::ExportCsv || task.withData) {
                    run("BEGIN READ ONLY");
                    transaction=true;
                    run("SELECT 1 FROM "+tableQualifiedName(connection,task.node)+" LIMIT 0");
                }
            } else if (p.driver==K::RisingWave) {
                run("BEGIN READ ONLY");
                transaction=true;
            } else if(p.driver==K::Doltgres) begin();
            else if(quesail::usesNativePostgres(p.driver)){
                run(p.driver==K::CockroachDb ? "BEGIN ISOLATION LEVEL SERIALIZABLE READ ONLY"
                                              : "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
                transaction=true;
            }
            else if(p.driver == K::Dolt) begin();
            else if(mysql(p.driver)){
                if (p.driver == K::PolarDbX) run("SET SESSION TRANSACTION_POLICY='TSO'");
                run("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
                run(p.driver == K::OceanBase
                    ? "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY"
                    : "START TRANSACTION WITH CONSISTENT SNAPSHOT");
                transaction=true;
            }
            else if(p.driver==K::SapHana && (a==A::ExportCsv || task.withData)) {
                begin();
                run("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
            }
            else if ((p.driver==K::HsqlDb || p.driver==K::Derby || p.driver==K::Ignite3) && (a==A::ExportCsv || task.withData)) begin();
            else if(p.driver==K::SQLite || p.driver==K::Access || isSpanner(p.driver) || (p.driver==K::Redshift && a==A::ExportCsv) || nativeCsv(p.driver))begin();
            else if (p.driver==K::Db2 && (a == A::ExportCsv || (a == A::ExportSql && task.withData))) {
                run("SET CURRENT ISOLATION RR");
                begin();
                run("LOCK TABLE "+tableQualifiedName(p,task.node)+" IN SHARE MODE");
            }
            else if (copiesCatalogTable(p.driver) && (a == A::ExportCsv || (a == A::ExportSql && task.withData))) {
                if (usesSchemaOnlyJdbc(p.driver)) begin();
                run("SET TRANSACTION ISOLATION LEVEL SERIALIZABLE");
                if (p.driver == K::OceanBaseOracle) begin();
            }
            else if (p.driver == K::Oracle && ((a == A::ExportSql && task.withData) || a == A::ExportCsv)) {
                const auto session = run("SELECT SYS_CONTEXT('USERENV','SESSION_USER') FROM dual");
                if (session.rows.value(0).value(0).toString() == "SYS")
                    fail("Oracle 一致性数据导出需要使用普通用户会话。");
                run("SET TRANSACTION READ ONLY");
                transaction = true;
            }
            auto schema=readDefinition();
            if (p.driver==K::Materialize && a==A::ExportSql && task.withData &&
                !schema.node.tableProperties.value("materializeWritable").toBool())
                fail("Materialize 来源同步表支持 CSV 数据导出，SQL 转储只包含定义。");
            if(mysql(p.driver) && !exactMySqlFiles)for(auto c:schema.columns)if(QRegularExpression("\\b(tinyblob|mediumblob|longblob|blob|binary|varbinary|bit|geometry|point|linestring|polygon|multipoint|multilinestring|multipolygon|geometrycollection)\\b",QRegularExpression::CaseInsensitiveOption).match(c.type).hasMatch() && a!=A::Dictionary)fail("此驱动的二进制字段导出尚未接通，未写出不完整文件");
            if(a==A::Dictionary) {
                auto escape=[](QString s){s.replace("|","\\|");s.replace('\n'," ");return s;};
                write(("# "+task.node.object+"\n\n| 字段 | 类型 | 允许 NULL | 主键顺序 | 默认值 |\n| --- | --- | --- | --- | --- |\n").toUtf8());
                qint64 done = 0;
                for (const auto& c : schema.columns) {
                    write(("| "+escape(c.name)+" | "+escape(c.type)+" | "+(c.nullable?"是":"否")+" | "+QString::number(c.primaryKey)+" | "+escape(c.defaultExpression)+" |\n").toUtf8());
                    if (backgroundProgress) backgroundProgress({++done, schema.columns.size(), TaskUnit::Items, "正在导出字段"});
                }
            } else if (a == A::ExportSql && p.driver == K::Oracle) {
                const auto& node = schema.node;
                write("-- Quesail Oracle table export. Prepare referenced tables before restoring.\n"
                      "-- SQL*Plus: run SET DEFINE OFF and SET SQLBLANKLINES ON before importing.\n");
                for (auto ddl : definition(*db, p, node, cancel)) {
                    if (!ddl.endsWith(';')) ddl += ';';
                    write((ddl + "\n").toUtf8());
                }
                if (task.withData)
                    out.rows = writeOracleTableInsertSql(*db, node.schema, node.object, {cancel, backgroundProgress}, write);
            } else {
                QStringList derbyDelayedForeignKeys;
                if (a == A::ExportSql) {
                    write("-- Quesail table export; triggers and grants are not included.\n");
                    const auto statements=p.driver==K::Derby && task.withData
                        ? derbyTableStructure(*db,p,task.node,cancel,&derbyDelayedForeignKeys)
                        : definition(*db,p,task.node,cancel);
                    for (auto ddl : statements) {
                        if (!ddl.endsWith(';')) ddl += ';';
                        write((ddl + "\n").toUtf8());
                    }
                }
                QStringList projected, expectedColumns, ordering;
                if (isInterSystems(p.driver) && (a==A::ExportCsv || task.withData)) {
                    for (const auto& field:schema.columns) {
                        if (a==A::ExportSql && (!interSystemsScalar(field) || !field.protectedReason.isEmpty() || field.autoIncrement))
                            fail("此表需要通过供应商工具导出投影列、对象列或 IDENTITY 数据。");
                        projected<<quoteIdentifier(field.name,p.driver);
                        expectedColumns<<field.name;
                    }
                    ordering<<"%ID";
                }
                if ((p.driver==K::Ignite3 || p.driver==K::Ignite2) && a==A::ExportCsv) {
                    for (const auto& field:schema.columns) {
                        if (p.driver==K::Ignite3 && !ignite3SqlTemporalPrecisionSupported(field.type))
                            fail("Ignite 3 SQL 读取会截断亚毫秒时间字段。请使用原生记录 API 备份数据。");
                        projected<<ignite3Identifier(field.name);
                        expectedColumns<<field.name;
                    }
                    for (const auto key:primaryKeyColumns(schema)) ordering<<projected[key];
                    if (ordering.isEmpty()) ordering=projected;
                }
                if ((isSpanner(p.driver) || p.driver==K::SapHana || p.driver==K::DuckDb || isStreamingSql(p.driver)) && (a==A::ExportCsv || task.withData)) {
                    for (const auto& field : schema.columns) {
                        projected<<quoteIdentifier(field.name,p.driver);
                        expectedColumns<<field.name;
                    }
                    if (p.driver!=K::DuckDb)
                        for (const auto field : primaryKeyColumns(schema)) ordering<<projected[field];
                    if (ordering.isEmpty() && isStreamingSql(p.driver))
                        for (const auto& field : projected) ordering<<"CAST("+field+" AS TEXT)";
                    if (ordering.isEmpty() && p.driver!=K::DuckDb) fail("整表导出需要读取主键，请检查目录权限。");
                }
                if (p.driver==K::Redshift && a==A::ExportCsv) {
                    for (const auto& field:schema.columns) {
                        if (!jdbcEditableScalarColumn(field))
                            fail("Redshift 分页导出需要可排序的标量字段，请使用查询结果的导出功能。");
                        projected<<quoteIdentifier(field.name,p.driver);
                        expectedColumns<<field.name;
                    }
                    ordering=projected;
                }
                if (p.driver==K::Access && (a==A::ExportCsv || task.withData)) {
                    for (const auto& field : schema.columns) {
                        projected<<accessIdentifier(field.name);
                        expectedColumns<<field.name;
                    }
                    for (const auto key : primaryKeyColumns(schema)) ordering<<projected[key];
                }
                if (p.driver==K::ManticoreSearch && (a==A::ExportCsv || task.withData)) {
                    for (const auto& field : schema.columns) {
                        if (!manticoreStoredColumn(field) && !field.attributes.isEmpty()) {
                            if (a==A::ExportSql) fail("搜索表含未存储的全文字段，数据只能从原始源重建。");
                            continue;
                        }
                        projected<<manticoreName(field.name,true);
                        expectedColumns<<field.name;
                        if (field.name=="id") ordering<<"`id` ASC";
                    }
                }
                if (p.driver==K::Tdengine) {
                    for (const auto& field:schema.columns) projected<<tdengineIdentifier(field.name);
                    for (const auto key:primaryKeyColumns(schema)) ordering<<tdengineIdentifier(schema.columns[key].name);
                    if (schema.engine=="SUPER_TABLE") {
                        projected<<"tbname";
                        ordering<<"tbname";
                    }
                }
                QStringList derbyIdentityRestore;
                auto derbyInsertSchema=schema;
                if (p.driver==K::Derby && (a==A::ExportCsv || task.withData)) {
                    for (const auto key:primaryKeyColumns(schema))
                        ordering<<quoteIdentifier(schema.columns[key].name,p.driver);
                    for (const auto& field:schema.columns) {
                        const auto name=quoteIdentifier(field.name,p.driver);
                        projected<<name;
                        expectedColumns<<field.name;
                        if (!task.withData) continue;
                        if (!jdbcEditableScalarColumn(field))
                            fail("Derby 带数据脚本需要可重放的标量字段。");
                        if (!field.autoIncrement) continue;
                        const auto prefix="ALTER TABLE "+tableQualifiedName(p,schema.node)+" ALTER COLUMN "+name;
                        const auto sequence=run("VALUES SYSCS_UTIL.SYSCS_PEEK_AT_IDENTITY("+literal(schema.node.schema,p.driver)+
                            ", "+literal(schema.node.object,p.driver)+")");
                        bool valid=false;
                        const auto next=sequence.rows.value(0).value(0).toLongLong(&valid);
                        if (!valid) fail("Derby 未返回可重放的标识列下一值。");
                        if (field.generation=="ALWAYS") {
                            write((prefix+" SET GENERATED BY DEFAULT;\n").toUtf8());
                            derbyIdentityRestore<<prefix+" SET GENERATED ALWAYS";
                        }
                        derbyIdentityRestore<<prefix+" RESTART WITH "+QString::number(next);
                    }
                    if (ordering.isEmpty()) {
                        if (!std::all_of(schema.columns.cbegin(),schema.columns.cend(),jdbcEditableScalarColumn))
                            fail("无主键表的完整导出需要全部字段可排序。");
                        ordering=projected;
                    }
                    for (auto& field:derbyInsertSchema.columns) {
                        if (field.autoIncrement) {
                            field.generation="BY DEFAULT";
                            field.protectedReason.clear();
                        }
                    }
                }
                if (p.driver==K::HsqlDb && (a==A::ExportCsv || task.withData)) {
                    for (const auto key:primaryKeyColumns(schema))
                        ordering<<quoteIdentifier(schema.columns[key].name,p.driver);
                    for (const auto& field:schema.columns) {
                        projected<<quoteIdentifier(field.name,p.driver);
                        expectedColumns<<field.name;
                        if (task.withData && (!jdbcEditableScalarColumn(field) ||
                            (field.autoIncrement && field.protectedReason.contains("标识"))))
                            fail("HyperSQL 带数据脚本需要能重放全部字段值的表，可改用 CSV 导出。");
                    }
                    if (ordering.isEmpty()) {
                        if (!std::all_of(schema.columns.cbegin(),schema.columns.cend(),jdbcEditableScalarColumn))
                            fail("无主键表的完整导出需要全部字段可排序。");
                        ordering=projected;
                    }
                }
                if (p.driver==K::Db2 && (a==A::ExportCsv || task.withData)) {
                    for (const auto key : primaryKeyColumns(schema))
                        ordering << quoteIdentifier(schema.columns[key].name,p.driver);
                    if (schema.columns.isEmpty()) fail("Db2 未返回可导出的字段。");
                    for (const auto& field : schema.columns) {
                        projected << quoteIdentifier(field.name,p.driver);
                        expectedColumns << field.name;
                    }
                }
                if (exactMySqlFiles && (a == A::ExportCsv || task.withData)) {
                    for (const auto key : primaryKeyColumns(schema))
                        ordering << quoteIdentifier(schema.columns[key].name,p.driver);
                    if (ordering.isEmpty()) {
                        if (!tiDb && p.driver != K::OceanBase) {
                            for (const auto& field : schema.columns)
                                ordering << "SHA2(CAST(" + quoteIdentifier(field.name,p.driver) + " AS BINARY),256)";
                        } else {
                            ordering << quoteIdentifier(tiDb ? "_tidb_rowid" : "__pk_increment",p.driver);
                        }
                    }
                }
                if (tiDb && a == A::ExportSql && task.withData)
                    write("SET @quesail_auto_random = @@SESSION.allow_auto_random_explicit_insert;\n"
                          "SET SESSION allow_auto_random_explicit_insert=1;\n");
                if (exactMySqlFiles && !tiDb) {
                    for (const auto& field : schema.columns)
                        projected << quoteIdentifier(field.name,p.driver);
                }
                QByteArray pagingState;
                if (cql) {
                    for (const auto& field : schema.columns) {
                        projected << quoteIdentifier(field.name, p.driver);
                        expectedColumns << field.name;
                    }
                }
                const auto cqlQuery = "SELECT " + projected.join(", ") + " FROM " + tableQualifiedName(p, task.node) +
                    (p.driver==K::ScyllaDb ? " BYPASS CACHE" : "");
                const auto restoreQuestDedup = p.driver==K::QuestDb && a==A::ExportSql && task.withData ?
                    questDbDedupRestoreSql(schema,schema.node) : QString{};
                if (!restoreQuestDedup.isEmpty())
                    write(("ALTER TABLE " + questDbName(schema.node) + " DEDUP DISABLE;\n").toUtf8());
                qint64 offset=0;bool header=false;
                if(a==A::ExportCsv || task.withData)for(;;) {
                    QueryLimits limits;
                    const bool igniteCursor=p.driver==K::Ignite2;
                    limits.maxRows = p.driver == K::Firebird || igniteCursor ? 100000 : 250;
                    limits.maxBytes = p.driver == K::Firebird ? 64 * 1024 * 1024 : igniteCursor ? 48 * 1024 * 1024 : 16 * 1024 * 1024;
                    limits.maxCellBytes = 1024 * 1024;
                    QueryResult page;
                    if (cql) {
                        auto fetched = db->readCqlPage(cqlQuery, {}, pagingState, limits, cancel);
                        if (fetched.result.cancelled || cancel->load()) fail("操作已停止");
                        if (!fetched.result.error.isEmpty()) fail(fetched.result.error);
                        if (fetched.result.truncated || fetched.result.cellTruncated)
                            fail("CQL 数据页超过完整导出上限。");
                        if (fetched.result.columns != expectedColumns)
                            fail("CQL 表字段在导出期间发生变化，请刷新目录后重试。");
                        if (!fetched.nextState.isEmpty() && fetched.nextState == pagingState)
                            fail("服务器返回了重复的 CQL 分页状态。");
                        pagingState = std::move(fetched.nextState);
                        page = std::move(fetched.result);
                    } else if (igniteCursor) {
                        page=checked(*db,"SELECT "+projected.join(", ")+" FROM "+tableQualifiedName(p,schema.node),
                            cancel,limits);
                    } else if (p.driver==K::IoTDb || p.driver==K::CnosDb) {
                        QStringList ordered;
                        for (const auto& field:schema.columns)
                            if (field.primaryKey) ordered<<(p.driver==K::CnosDb?cnosDbIdentifier(field.name):iotdbColumnName(p,field));
                        const auto query=p.driver==K::CnosDb?cnosDbSelect(schema,{},ordered,limits.maxRows,offset):
                            iotdbSelect(p,schema,{},ordered,limits.maxRows,offset);
                        page=checked(*db,query,cancel,limits);
                        if (p.driver==K::CnosDb) cnosDbTypeRows(page,schema);
                        else iotdbNormalizeResult(p,schema,page);
                    } else page = checked(*db,pageSql(p,task.node,offset,ordering,projected),cancel,limits);
                    if (isInterSystems(p.driver) && (page.truncated || page.cellTruncated || page.columns!=expectedColumns))
                        fail("InterSystems 表导出未完整读取，输出未保存。");
                    if (p.driver==K::Tdengine && (page.truncated || page.cellTruncated))
                        fail("TDengine 整表导出包含截断值，未保存不完整文件");
                    if (p.driver==K::HsqlDb && (page.columns!=expectedColumns || page.truncated || page.cellTruncated))
                        fail("HyperSQL 导出过程中字段已变化或返回数据不完整。");
                    if (p.driver==K::Db2 && page.columns != expectedColumns)
                        fail("Db2 导出期间表字段已变化，请重新读取。");
                    if ((p.driver==K::Ignite3 || igniteCursor) &&
                        (page.columns!=expectedColumns || page.truncated || page.cellTruncated))
                        fail("Ignite 导出期间字段发生变化或超过完整结果上限。");
                    if (p.driver==K::Redshift || p.driver==K::ManticoreSearch || p.driver==K::Access || isSpanner(p.driver) || p.driver==K::SapHana || p.driver==K::DuckDb || p.driver==K::HsqlDb || p.driver==K::Derby || isStreamingSql(p.driver)) {
                        if (page.columns!=expectedColumns || page.truncated || page.cellTruncated)
                            fail("导出期间字段发生变化或数据超出完整读取范围。");
                        if (a==A::ExportSql) {
                            page.columnTypes.clear();
                            for (const auto& name : page.columns) {
                                const auto field=std::find_if(schema.columns.cbegin(),schema.columns.cend(),[&](const auto& c){return c.name==name;});
                                if (field==schema.columns.cend()) fail("导出字段目录已变化。");
                                page.columnTypes<<field->type;
                            }
                            const bool scoped=isSpanner(p.driver) || p.driver==K::SapHana || p.driver==K::DuckDb || p.driver==K::HsqlDb || isStreamingSql(p.driver);
                            const auto inserts=p.driver==K::Derby ? projectTableInsert(page,derbyInsertSchema,p.driver).result :
                                scoped ? projectTableInsert(page,schema,p.driver).result : page;
                            write(exportInsertRows(inserts,p.driver,(scoped || p.driver==K::Derby) ? schema.node.schema : QString{},task.node.object,cancel));
                            out.rows+=page.rows.size();
                            offset+=page.rows.size();
                            if (backgroundProgress) backgroundProgress({out.rows,0,TaskUnit::Rows,"正在导出数据"});
                            if (page.rows.size()<250) break;
                            continue;
                        }
                    }
                    if (a == A::ExportSql && (isInterSystems(p.driver) || p.driver==K::Firebird || p.driver==K::QuestDb || p.driver==K::KwDb || copiesCatalogTable(p.driver) || exactMySqlFiles)) {
                        QueryResult inserts;
                        inserts.rows.resize(page.rows.size());
                        for (int col = 0; col < page.columns.size(); ++col) {
                            const auto column = std::find_if(schema.columns.cbegin(), schema.columns.cend(),
                                [&](const auto& field) { return field.name == page.columns[col]; });
                            if (column == schema.columns.cend()) fail("表字段在导出期间发生变化。");
                            if (!column->generatedExpression.isEmpty() || column->protectedReason.contains("生成")) continue;
                            inserts.columns << page.columns[col];
                            const auto type = page.columnTypes.value(col);
                            inserts.columnTypes << ((p.driver==K::QuestDb || type.isEmpty()) ? column->type : type);
                            for (int row = 0; row < page.rows.size(); ++row)
                                inserts.rows[row] << page.rows.at(row).value(col);
                        }
                        const auto owner = exactMySqlFiles ? schema.node.database : schema.node.schema;
                        const bool includeIdentity=p.driver==K::Firebird && std::any_of(schema.columns.cbegin(),schema.columns.cend(),[](const auto& field) {
                            return field.autoIncrement && field.generation=="ALWAYS";
                        });
                        write(exportInsertRows(inserts,p.driver,owner,schema.node.object,cancel,includeIdentity));
                        out.rows += inserts.rows.size();
                        offset += page.rows.size();
                        if (backgroundProgress) backgroundProgress({out.rows, 0, TaskUnit::Rows, "正在导出数据"});
                        if (page.rows.size() < 250) break;
                        continue;
                    }
                    if(!header && a==A::ExportCsv){QByteArray line;for(auto col:page.columns){if(!line.isEmpty())line+=',';line+=csvValue(col);}write(line+"\r\n");header=true;}
                    QStringList names;for(auto col:page.columns)names<<quoteIdentifier(col,p.driver);
                    for(auto row:page.rows) {
                        QByteArray line;if(a==A::ExportCsv){for(auto v:row){if(!line.isEmpty())line+=',';line+=csvValue(v);}line+="\r\n";}
                        else {QStringList values,insertNames;for(int col=0;col<row.size();++col){auto c=std::find_if(schema.columns.begin(),schema.columns.end(),[&](const auto& c){return c.name==page.columns[col];});if(c!=schema.columns.end() && (!c->generatedExpression.isEmpty() || c->protectedReason.contains("生成")))continue;values<<literal(row[col],p.driver);insertNames<<names[col];}if(values.isEmpty())fail("没有可写入脚本的字段");line=("INSERT INTO "+tableQualifiedName(p,task.node)+" ("+insertNames.join(", ")+") VALUES ("+values.join(", ")+");\n").toUtf8();}
                        write(line);++out.rows;
                    }
                    if (backgroundProgress) backgroundProgress({out.rows, 0, TaskUnit::Rows, "正在导出数据"});
                    offset+=page.rows.size();
                    if (igniteCursor || (cql ? pagingState.isEmpty() : page.rows.size() < 250)) break;
                }
                for (const auto& statement:derbyIdentityRestore) write((statement+";\n").toUtf8());
                for (const auto& statement:derbyDelayedForeignKeys) write((statement+";\n").toUtf8());
                if (!restoreQuestDedup.isEmpty()) write((restoreQuestDedup + ";\n").toUtf8());
                if (tiDb && a == A::ExportSql && task.withData)
                    write("SET SESSION allow_auto_random_explicit_insert=@quesail_auto_random;\n");
            }
            if (p.driver==K::Tdengine) {
                const auto current=readTdengineTable(*db,schema.node,cancel,false);
                if (current.node.key!=schema.node.key || current.columns!=schema.columns)
                    fail("TDengine 表定义在导出期间发生变化");
            }
            if (p.driver==K::QuestDb) {
                const auto current = readQuestDbTable(*db,schema.node,cancel,false);
                if (current.node.key != schema.node.key || current.columns != schema.columns)
                    fail("QuestDB 表的定义在导出期间变化，请重新读取");
            }
            if (cql) {
                const auto current = readCqlDataSchema(*db, connection, schema.node, cancel);
                const auto sameColumn = [](const TableColumn& first, const TableColumn& second) {
                    return first.name == second.name && first.type == second.type && first.primaryKey == second.primaryKey;
                };
                if (!std::equal(schema.columns.cbegin(), schema.columns.cend(),
                    current.columns.cbegin(), current.columns.cend(), sameColumn))
                    fail("CQL 表字段在导出期间发生变化，请刷新目录后重试。");
            }
            commit();if(cancel->load())fail("导出已停止");if(!output.commit())fail(output.errorString());out.report=QString("已保存 %1 行到 %2").arg(out.rows).arg(task.path);out.applied=true;
        } else if (a==A::ImportCsv && warehouse) {
            QFile file(task.path);
            if (!file.open(QIODevice::ReadOnly)) fail(file.errorString());
            if (file.peek(3)==QByteArray::fromHex("efbbbf")) file.read(3);
            const auto table=readTableDefinition(*db,connection,task.node,cancel,false);
            QVector<CsvField> row;
            if (!csvRow(file,row,cancel)) fail("CSV 文件为空。");
            QStringList columns;
            QVector<TableColumn> schema;
            for (const auto& field:row) {
                const auto name=decode(field.value);
                const auto found=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& column) {
                    return column.name.compare(name,Qt::CaseInsensitive)==0;
                });
                if (found==table.columns.cend()) fail("CSV 字段不在目标表中："+name);
                const auto identifier=quoteIdentifier(found->name,p.driver);
                if (columns.contains(identifier)) fail("CSV 表头重复："+name);
                columns<<identifier;
                schema<<*found;
            }
            QStringList selections;
            qsizetype bytes=0;
            while (csvRow(file,row,cancel)) {
                if (row.size()!=schema.size()) fail("CSV 列数与表头不一致。");
                if (selections.size()>=std::min(task.maxRows,1000)) fail("单次导入最多 1000 行。");
                QStringList values;
                for (int i=0;i<row.size();++i)
                    values<<warehouseValueSql(!row[i].quoted && row[i].value.isEmpty() ? QVariant{} : QVariant(decode(row[i].value)),schema[i]);
                selections<<"SELECT "+values.join(", ");
                bytes+=selections.back().toUtf8().size();
                if (bytes>8*1024*1024) fail("单次导入超出 8 MiB 语句限制。");
                if (backgroundProgress && selections.size()%50==0)
                    backgroundProgress({file.pos(),file.size(),TaskUnit::Bytes,"正在校验 CSV"});
            }
            if (cancel->load()) fail("导入已停止。");
            if (!selections.isEmpty()) {
                irreversibleStarted=true;
                run("INSERT INTO "+tableQualifiedName(connection,table.node)+" ("+columns.join(", ")+") "+
                    selections.join(" UNION ALL "));
            }
            out.rows=selections.size();
            out.applied=true;
            out.report=QString("已导入 %1 行。").arg(out.rows);
        } else if (a==A::ImportCsv && isStreamingSql(p.driver)) {
            const bool rising=p.driver==K::RisingWave;
            const auto schema=readTableDefinition(*db,connection,task.node,cancel,false);
            if (rising ? !canInsertRisingWaveRows(connection,schema) : !canEditMaterializeRows(connection,schema))
                fail("请选择由 SQL 管理的可写表。");
            auto input=task;
            input.maxRows=qMin(input.maxRows,1000);
            const auto rows=readKeyedCsv(input,schema,cancel);
            if (rows.isEmpty()) fail("CSV 没有可导入的数据。");
            const auto selected=rows.front().touched;
            QStringList fields,values;
            QVector<QVariant> bindings;
            for (int i=0;i<schema.columns.size();++i)
                if (selected.contains(i)) fields<<quoteIdentifier(schema.columns[i].name,p.driver);
            if (fields.isEmpty() || fields.size()*rows.size()>10000) fail("每批最多导入 10000 个字段值。");
            qsizetype bytes=0;
            for (const auto& row : rows) {
                QStringList markers;
                for (int i=0;i<schema.columns.size();++i) {
                    if (!selected.contains(i)) continue;
                    const auto& value=row.values[i];
                    bytes+=value.userType()==QMetaType::QByteArray ? value.toByteArray().size() : value.toString().toUtf8().size();
                    if (bytes>8*1024*1024) fail("本批 CSV 超过 8 MiB 写入上限。");
                    markers<<bindDataColumn(bindings,value,p.driver,schema.columns[i]);
                }
                values<<"("+markers.join(", ")+")";
            }
            if (rising) run("SET RW_IMPLICIT_FLUSH = true");
            irreversibleStarted=true;
            const auto inserted=db->executeBound("INSERT INTO "+tableQualifiedName(connection,schema.node)+" ("+
                fields.join(", ")+") VALUES "+values.join(", "),bindings,{1,8192,1024},cancel);
            if (inserted.cancelled || cancel->load()) fail("导入已停止，请刷新确认写入状态。");
            if (!inserted.error.isEmpty()) fail(inserted.error);
            out.applied=true;
            out.rows=inserted.affectedRows;
            out.report=QString("已导入 %1 行。").arg(out.rows);
        }else if(a==A::ImportCsv && p.driver==K::KwDb && kwdbTimeSeries(
            readKwDbTable(*db,connection,task.node,cancel,false).node)) {
            const auto schema=readKwDbTable(*db,connection,task.node,cancel,false);
            auto input=task;
            input.maxRows=qMin(input.maxRows,1000);
            const auto rows=readKeyedCsv(input,schema,cancel);
            const auto imported=appendKwDbTimeSeries(*db,connection,schema,rows,cancel);
            out.rows=imported.inserted;
            out.error=imported.error;
            out.cancelled=imported.cancelled;
            out.commitUnknown=imported.commitUnknown;
            out.applied=!out.cancelled && out.error.isEmpty();
            out.partial=!out.applied && (out.rows>0 || out.commitUnknown);
            out.report=QString("已确认导入 %1 行。").arg(out.rows);
        }else if(a==A::ImportCsv && (cql || p.driver==K::Tdengine || p.driver==K::IoTDb || p.driver==K::CnosDb)) {
            const auto schema=cql ? readCqlDataSchema(*db,connection,task.node,cancel) :
                                    p.driver==K::IoTDb ? readIoTDbTable(*db,connection,task.node,cancel,false) :
                                    p.driver==K::CnosDb ? readCnosDbTable(*db,connection,task.node,cancel,false) :
                                    readTdengineTable(*db,task.node,cancel,false);
            auto input=task;
            if (!cql) input.maxRows=qMin(input.maxRows,1000);
            const auto rows=readKeyedCsv(input,schema,cancel);
            const auto imported=cql ? appendCqlRows(*db,connection,schema,rows,cancel) :
                                      p.driver==K::IoTDb ? writeIoTDbRows(*db,connection,schema,rows,cancel) :
                                      p.driver==K::CnosDb ? writeCnosDbRows(*db,connection,schema,rows,cancel) :
                                      writeTdengineRows(*db,connection,schema,rows,cancel);
            out.rows=imported.inserted;
            out.error=imported.error;
            out.cancelled=imported.cancelled;
            out.commitUnknown=imported.commitUnknown;
            out.applied=!out.cancelled && out.error.isEmpty();
            out.partial=!out.applied && (out.rows>0 || out.commitUnknown);
            out.report=QString("已确认导入 %1 行。").arg(out.rows);
            if (out.partial) out.error=out.report+"\n"+out.error;
        }else if(a==A::ImportCsv) {
            QFile file(task.path);if(!file.open(QIODevice::ReadOnly))fail(file.errorString());
            const auto sourceBytes = file.size();
            if (backgroundProgress) backgroundProgress({0, sourceBytes, TaskUnit::Bytes, "正在读取 CSV"});
            if(file.peek(3)==QByteArray::fromHex("efbbbf"))file.read(3);QVector<CsvField> row;if(!csvRow(file,row,cancel))fail("CSV 文件为空");
            const bool sqlServerImport = p.driver == K::SQLServer;
            const bool typedPgwireImport=(p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::KwDb);
            const bool snowflakeImport=p.driver==K::Snowflake;
            const bool databricksImport=p.driver==K::DatabricksSql;
            const bool typed = isInterSystems(p.driver) || isH2Family(p.driver) || p.driver==K::Derby || p.driver==K::HsqlDb || p.driver==K::Ignite3 || p.driver==K::Ignite2 || p.driver==K::QuestDb || hasAnalyticalJdbcWorkbench(p.driver) || typedTableData(p.driver) || p.driver==K::Access || isSpanner(p.driver) || p.driver==K::SapHana || sqlServerImport || typedPgwireImport ||
                usesPostgresJdbcBindings(p.driver) || snowflakeImport || databricksImport;
            const bool bound = usesVerifiedJdbcBaseTables(p.driver) || usesInformixObjectCatalog(p.driver) || nativeCsv(p.driver) || typed || exactMySqlFiles;
            if (p.driver == K::Oracle) {
                run("ALTER SESSION SET NLS_CALENDAR='GREGORIAN'");
                run("SET TRANSACTION ISOLATION LEVEL READ COMMITTED");
            }
            if (tiDb) run("SET SESSION allow_auto_random_explicit_insert=1");
            if (exactMySqlFiles && !tiDb && p.driver != K::PolarDbX && p.driver != K::Dolt && p.driver != K::TdSql)
                run("SET SESSION foreign_key_checks=1");
            if (sqlServerImport) {
                if (isSystemCatalogNode(p.driver, task.node)) fail("不能通过导入工具修改系统表。");
                run("SET XACT_ABORT ON;");
                run("SET LOCK_TIMEOUT 10000;");
            }
            if (bound && !databricksImport) begin();
            if (sqlServerImport) {
                const auto identity = queryEditTableIdentity(*db, task.node, cancel, p.driver);
                if (identity.isEmpty()) fail("仅可向普通 SQL Server 用户表导入。");
                run("SELECT TOP (1) 1 FROM " + tableQualifiedName(p, task.node) + " WITH (TABLOCKX,HOLDLOCK)");
                if (identity != queryEditTableIdentity(*db, task.node, cancel, p.driver))
                    fail("导入期间表已变化，请刷新目录重试。");
            }
            if (p.driver == K::Oracle) run("LOCK TABLE " + tableQualifiedName(p, task.node) + " IN ROW EXCLUSIVE MODE NOWAIT");
            if (p.driver==K::Db2) run("LOCK TABLE "+tableQualifiedName(p,task.node)+" IN EXCLUSIVE MODE");
            if ((copiesCatalogTable(p.driver) || p.driver==K::SapHana) && queryEditTableIdentity(*db, task.node, cancel, p.driver).isEmpty())
                fail("仅可向普通用户表导入。");
            auto schema=readDefinition();QVector<TableColumn> columns;QSet<QString> seen;QStringList names;
            if (p.driver==K::QuestDb && !canInsertQuestDbRows(p,schema))
                fail("QuestDB CSV 追加需要可写且未启用去重的表");
            for(const auto& f:row) {
                auto name=decode(f.value);if(seen.contains(name))fail("CSV 表头重复");seen.insert(name);
                auto found=std::find_if(schema.columns.begin(),schema.columns.end(),[&](const auto& c){return c.name==name;});
                if(found==schema.columns.end())fail("CSV 字段不在目标表中："+name);
                if (bound && (!found->generatedExpression.isEmpty() ||
                    (found->autoIncrement && found->generation=="ALWAYS") || (!snowflakeImport && found->type=="ARRAY") ||
                    (databricksImport && found->type.contains('<')) ||
                    (typed && !found->protectedReason.isEmpty()) || (p.driver==K::Access && !accessWritableColumn(*found)) ||
                    (isSpanner(p.driver) && !(p.driver==K::SpannerPostgres ?
                        spannerPostgresScalarColumn(*found) : spannerScalarColumn(*found))) || (p.driver==K::SapHana && !hanaScalarColumn(*found)) ||
                    (isInterSystems(p.driver) && (!interSystemsScalar(*found) || found->autoIncrement)) ||
                    (usesVerifiedJdbcBaseTables(p.driver) && (!jdbcEditableScalarColumn(*found) || !found->protectedReason.isEmpty())) ||
                    (usesInformixObjectCatalog(p.driver) && (!informixScalarColumn(*found) || found->autoIncrement))))
                    fail("CSV 包含不可直接导入的字段：" + name);
                columns<<*found;names<<quoteIdentifier(name,p.driver);
            }
            if (p.driver==K::QuestDb)
                for (const auto& field:schema.columns)
                    if (questDbDesignated(field) && !seen.contains(field.name))
                        fail("CSV 表头必须包含 QuestDB 指定时间戳");
            if (p.driver == K::TdSql && !schema.tdSqlShardKey.isEmpty() && !seen.contains(schema.tdSqlShardKey))
                fail("CSV 表头必须包含 TDSQL 分表键。");
            if (p.driver == K::Dolt && queryEditTableIdentity(*db,task.node,cancel,p.driver).isEmpty())
                fail("仅可向 Dolt 可写分支的普通表导入。");
            if(mysql(p.driver) && p.driver != K::Dolt) {auto engine=run("SELECT engine FROM information_schema.tables WHERE table_schema="+literal(task.node.database,p.driver)+" AND table_name="+literal(task.node.object,p.driver));if(engine.rows.isEmpty() || engine.rows[0][0].toString().compare("InnoDB",Qt::CaseInsensitive))fail("CSV 整批导入目前要求 InnoDB 事务表");}
            if(task.maxRows<1 || task.maxRows>1000000)fail("导入行数上限无效");if (!transaction) begin();
            if (p.driver==K::QuestDb && db->transactionState()!=TransactionState::Active)
                fail("QuestDB 未开启插入事务");
            const auto header = "INSERT INTO "+tableQualifiedName(p,schema.node)+" ("+names.join(", ")+")"+
                (quesail::usesNativePostgres(p.driver) && !usesGaussWireCatalog(p.driver) && p.driver!=K::Doltgres?" OVERRIDING SYSTEM VALUE":"")+
                (snowflakeImport ? " SELECT " : " VALUES (");
            QStringList markers;
            if (bound && !typed)
                for (qsizetype i=0; i<names.size(); ++i) markers << "?";
            const auto statement = header + markers.join(", ") + ")";
            while(csvRow(file,row,cancel)) {
                if (isSpanner(p.driver) && (out.rows>=10000 || (out.rows+1)*columns.size()>20000))
                    fail("Spanner 每批最多导入 10000 行、20000 个字段值。");
                if(out.rows>=task.maxRows)fail("文件超过指定导入行数上限，整批已停止");if(row.size()!=columns.size())fail(QString("第 %1 行字段数量不匹配").arg(out.rows+2));QStringList values;
                QVector<QVariant> bindings;
                QStringList typedMarkers,manticoreColumns;
                for(int i=0;i<row.size();++i) {
                    QVariant value;
                    if(row[i].quoted || row[i].value!="\\N") {
                        const bool blob = csvBinaryField(columns[i].type, p.driver);
                        if(blob){if(!row[i].value.startsWith("base64:"))fail("二进制字段需要 base64: 编码");auto encoded=row[i].value.mid(7);auto decoded=QByteArray::fromBase64(encoded);if(decoded.toBase64()!=encoded)fail("Base64 内容无效");value=encoded.isEmpty()?QByteArray(""):decoded;}
                        else value=row[i].value.isEmpty()?QStringLiteral(""):decode(row[i].value);
                    }
                    if (p.driver==K::ManticoreSearch) {
                        if (!value.isValid() || value.isNull()) continue;
                        manticoreColumns<<manticoreName(columns[i].name,true);
                        values<<manticoreValue(value,columns[i]);
                    } else if (typed) {
                        if (p.driver==K::QuestDb && columns[i].type=="BINARY" && value.isValid())
                            fail("QuestDB 的 PGWire 不支持导入二进制字段");
                        auto marker = bindDataColumn(bindings, value, p.driver, columns[i]);
                        if (sqlServerImport && QStringList{"geometry","geography","hierarchyid"}.contains(columns[i].type.toLower()))
                            marker = "CONVERT(" + columns[i].type.toLower() + ", " + marker + ")";
                        typedMarkers << marker;
                    }
                    else if (bound) bindings << value;
                    else values << literal(value,p.driver);
                }
                if (p.driver==K::ManticoreSearch) {
                    if (manticoreColumns.isEmpty()) fail("CSV 行必须包含至少一个可写值。");
                    run("INSERT INTO "+tableQualifiedName(p,schema.node)+" ("+manticoreColumns.join(", ")+
                        ") VALUES ("+values.join(", ")+")");
                } else if (bound) {
                    const auto inserted = db->executeBound(typed ? header + typedMarkers.join(", ") +
                        (snowflakeImport ? "" : ")") : statement, bindings, {}, cancel);
                    if (inserted.cancelled || cancel->load()) fail("操作已停止");
                    if (!inserted.error.isEmpty()) fail(inserted.error);
                } else run(header + values.join(", ") + ")");
                ++out.rows;
                if (backgroundProgress && out.rows % 50 == 0)
                    backgroundProgress({file.pos(), sourceBytes, TaskUnit::Bytes, "正在导入数据"});
            }
            if (backgroundProgress) backgroundProgress({file.pos(), sourceBytes, TaskUnit::Bytes, "正在提交事务"});
            commit();out.applied=true;out.report=QString("已追加导入 %1 行").arg(out.rows);
        }else if (p.driver==K::ManticoreSearch && a==A::TablePrivileges) {
            out.result=run("SHOW PERMISSIONS");
            const auto target=std::find_if(out.result.columns.cbegin(),out.result.columns.cend(),
                [](const auto& name){return name.compare("target",Qt::CaseInsensitive)==0;});
            if (target==out.result.columns.cend()) fail("Manticore 权限结果未返回目标列。");
            const auto index=target-out.result.columns.cbegin();
            const auto& name=task.node.object;
            auto& rows=out.result.rows;
            rows.erase(std::remove_if(rows.begin(),rows.end(),[&](const auto& row) {
                const auto pattern=row.value(index).toString();
                if (pattern==name) return false;
                if (pattern.isEmpty()) return true;
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
                return !QRegularExpression::fromWildcard(pattern,Qt::CaseSensitive,
                    QRegularExpression::NonPathWildcardConversion).match(name).hasMatch();
#else
                return !QRegExp(pattern,Qt::CaseSensitive,QRegExp::Wildcard).exactMatch(name);
#endif
            }),rows.end());
            out.applied=true;
            out.report="已列出匹配当前表的授权规则。";
        }else if (impala && a==A::TablePrivileges && p.user.isEmpty()) {
            const auto current=run("SELECT user()").rows.value(0).value(0).toString();
            if (current.isEmpty()) fail("Impala 未返回当前用户。");
            out.result=run("SHOW GRANT USER "+quoteIdentifier(current,p.driver)+" ON TABLE "+tableQualifiedName(connection,task.node));
            out.applied=true;
        }else {
            if (p.driver==K::Materialize && (a==A::DeleteRows || a==A::Rename || a==A::Drop || a==A::GrantPrivileges)) {
                const auto table=readMaterializeTable(*db,connection,task.node,cancel,false);
                if (a==A::DeleteRows && !canWriteMaterializeTable(connection,table))
                    fail("来源同步表不能在 Materialize 中清空。");
            } else if (a==A::DeleteRows && p.driver==K::RisingWave) {
                const auto table=readRisingWaveTable(*db,connection,task.node,cancel,false);
                if (table.node.tableProperties.value("risingWaveAppendOnly").toBool())
                    fail("仅追加的 RisingWave 表不能清空。");
                run("SET RW_IMPLICIT_FLUSH = true");
            } else if(a==A::DeleteRows){bool transactional=p.driver!=K::CnosDb && p.driver!=K::IoTDb && p.driver!=K::Tdengine && p.driver!=K::DatabricksSql && p.driver!=K::ManticoreSearch && p.driver!=K::QuestDb && p.driver!=K::BigQuery && p.driver!=K::Spanner && !warehouse;if(mysql(p.driver)){auto engine=run("SELECT engine FROM information_schema.tables WHERE table_schema="+literal(task.node.database,p.driver)+" AND table_name="+literal(task.node.object,p.driver));transactional=!engine.rows.isEmpty() && engine.rows[0][0].toString().compare("InnoDB",Qt::CaseInsensitive)==0;}if(transactional)begin();}
            if(a==A::Truncate && (p.driver==K::SQLite || isInterSystems(p.driver) || usesPostgresCatalogDdl(p.driver)))begin();
            if(a==A::BuildBI){auto schema=readTableDefinition(*db,p,task.node,cancel,false);if(std::none_of(schema.columns.begin(),schema.columns.end(),[&](auto c){return c.name==task.dimension;}))fail("分组字段不存在");}
            if(tableActionWrites(a) && !transaction)irreversibleStarted=true;
            if ((isInterSystems(p.driver) && a==A::Check) || (p.driver==K::Cache && a==A::Analyze)) {
                const auto table=readInterSystemsTable(*db,connection,task.node,cancel,false);
                const auto className=table.node.tableProperties.value("interSystemsClass").toString();
                if (table.node.key.isEmpty() || className.isEmpty()) fail("请选择普通 InterSystems 持久类表。");
                if (p.driver==K::Cache && a==A::Analyze &&
                    !table.node.tableProperties.value("interSystemsWritable").toBool())
                    fail("请选择 Caché 的可写普通基表。");
                const auto operation=a==A::Check ? IrisSourceAction::ValidateIndexes : IrisSourceAction::TuneCacheTable;
                const auto argument=p.driver==K::Cache ? interSystemsRelationName(table.node,p.driver) : QString("indexes");
                const auto validation=db->irisSource({operation,className,argument,{},{}},cancel);
                if (validation.cancelled || cancel->load()) fail("操作已停止。");
                if (!validation.error.isEmpty()) fail(validation.error);
                const auto outcome=validation.rows.value(0);
                if (validation.rows.size()!=1 || outcome.value(3).toString()!="1")
                    fail(outcome.value(5).toString().isEmpty()?QString("未收到表维护结果。"):outcome.value(5).toString());
                out.result.columns=QStringList{a==A::Check?"索引校验":"统计分析"};
                const auto details=outcome.value(0).toString().trimmed();
                out.result.rows={{a==A::Check?QString("通过"):details.isEmpty()?QString("已更新"):details}};
            } else if (p.driver == K::TdSql && (a == A::Analyze || a == A::Check || a == A::Optimize)) {
                const auto source = readTableDefinition(*db,p,task.node,cancel,false);
                if (source.tdSqlLayout.isEmpty()) fail("无法确认需维护的 TDSQL 用户表。");
                if (source.tdSqlLayout == "single") {
                    out.result = run("/*shardkey_hash:0*/" + sql);
                } else {
                    const auto shards = readTdSqlSets(*db,cancel);
                    for (const auto& shard : shards) {
                        auto result = run("/*sets:" + shard + "*/" + sql);
                        const auto type = result.columns.indexOf("Msg_type");
                        const auto message = result.columns.indexOf("Msg_text");
                        if (type >= 0 && message >= 0)
                            for (const auto& row : result.rows)
                                if (row.value(type).toString().compare("error",Qt::CaseInsensitive) == 0)
                                    fail(shard + " · " + row.value(message).toString());
                        maintainedShards << shard;
                        auto columns = result.columns;
                        columns << "分片";
                        if (out.result.columns.isEmpty()) out.result.columns = columns;
                        if (columns != out.result.columns)
                            fail("各分片返回了不同的维护结果列。");
                        for (auto& row : result.rows) {
                            row << shard;
                            out.result.rows << row;
                        }
                    }
                }
            } else {
                out.result=run(sql);
            }
            out.rows=out.result.affectedRows;
            if((mysql(p.driver) || p.driver==K::GBase8a) && (a==A::Check || a==A::Analyze || a==A::Optimize || a==A::Repair)){int type=out.result.columns.indexOf("Msg_type"),message=out.result.columns.indexOf("Msg_text");if(type>=0 && message>=0)for(auto row:out.result.rows)if(row[type].toString().compare("error",Qt::CaseInsensitive)==0)fail(row[message].toString());}
            if(a==A::Truncate && p.driver==K::SQLite){auto exists=run("SELECT count(*) FROM sqlite_schema WHERE name='sqlite_sequence'");if(exists.rows[0][0].toInt())run("DELETE FROM sqlite_sequence WHERE name="+literal(task.node.object,p.driver));}
            commit();out.applied=true;if(a==A::CountRows && !out.result.rows.isEmpty())out.rows=out.result.rows[0][0].toLongLong();out.report=tableActionName(a)+QString("完成，%1 行。").arg(out.rows);if(a==A::Check || a==A::Analyze || a==A::Optimize || a==A::Repair || a==A::GrantPrivileges)out.report=tableActionName(a)+"完成。请查看数据库返回的信息。";if(a==A::Truncate)out.report="已完成截断操作。";if(a==A::BuildBI){out.rows=out.result.rows.size();out.report=QString("已统计 %1 个分组。").arg(out.rows);}
        }
    }catch(const std::exception& e) {
        out.error=QString::fromUtf8(e.what());out.cancelled=cancel->load();out.commitUnknown=committing || (irreversibleStarted && (out.cancelled || QRegularExpression("connection|connect|closed|lost|transport|network|ORA-031|DPI-1080",QRegularExpression::CaseInsensitiveOption).match(out.error).hasMatch()));
        if(transaction && db){
            try {
                if (hasGaussDatabaseNode(p.driver)) {
                    gaussTransaction(*db,TransactionAction::Rollback,cancellation());
                } else if (p.driver==K::GBase8a && a==A::GenerateData) {
                    checked(*db,"ROLLBACK",cancellation());
                } else if (usesTableTransaction(p.driver)) {
                    const auto rolledBack = db->transaction(TransactionAction::Rollback, cancellation());
                    if (!rolledBack.error.isEmpty()) fail(rolledBack.error);
                } else checked(*db,"ROLLBACK",cancellation());
                out.rolledBack=!committing;
            } catch(...) { db.reset();out.rolledBack=!committing; }
        }
        const bool guardedCopy = p.driver==K::Phoenix || isInterSystems(p.driver) || isStreamingSql(p.driver) || verifiesCopyIdentity(p.driver);
        if (created && db && guardedCopy && !out.commitUnknown && !destinationIdentity.isEmpty()) {
            try {
                const auto current=(isStreamingSql(p.driver) || isInterSystems(p.driver)) ?
                    readTableDefinition(*db,scopeDatabase(p,destination),destination,cancellation(),false).node.key :
                    queryEditTableIdentity(*db,destination,cancellation(),p.driver);
                if (current==destinationIdentity) {
                    checked(*db, "DROP TABLE " + tableQualifiedName(p, destination), cancellation());
                    created = false;
                }
            } catch (...) {}
        } else if (created && !out.rolledBack && db && !guardedCopy) {
            try { checked(*db, "DROP TABLE " + tableQualifiedName(p, destination), cancellation()); created = false; }
            catch (...) {}
        }
        out.partial = (created && guardedCopy) ||
            ((created || (irreversibleStarted && a == A::DeleteRows)) && !out.rolledBack) ||
            (!maintainedShards.isEmpty() && tableActionWrites(a));
        if (p.driver==K::Phoenix && a==A::ImportCsv) {
            out.partial=out.rows>0 || out.commitUnknown;
            if (out.partial) out.report=QString("已确认提交 %1 行。").arg(out.rows);
        }
        if (p.driver==K::Phoenix && created && (a==A::CopyData || a==A::CopyStructure))
            out.report="已创建 Phoenix 目标表 "+destination.object+"，复制未完成。";
        if (!maintainedShards.isEmpty())
            out.report = "已完成维护的分片：" + maintainedShards.join("、");
    }
    return out;
}
}
