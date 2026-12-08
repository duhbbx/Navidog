#include "table_design_internal.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/source_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/transwarp_catalog.hpp"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QSet>
#include <algorithm>
namespace quesail {
using namespace design;
QString tableObjectKindKey(TableObjectKind kind){switch(kind){case TableObjectKind::Index:return "index";case TableObjectKind::ForeignKey:return "foreignKey";case TableObjectKind::Check:return "check";case TableObjectKind::Trigger:return "trigger";}return {};}
QString tableObjectKindName(TableObjectKind kind){switch(kind){case TableObjectKind::Index:return "索引";case TableObjectKind::ForeignKey:return "外键";case TableObjectKind::Check:return "检查";case TableObjectKind::Trigger:return "触发器";}return {};}
static QString unquoteTableIdentifier(const QString& token, K kind) {
    if (kind == K::HighGo && token.startsWith("U&\"", Qt::CaseInsensitive))
        return decodeIvorySqlIdentifier(token);
    return unquote(token);
}
QString formatIdentifierList(const QStringList& values,DatabaseKind k){QStringList out;for(auto s:values)out<<tableDdlIdentifier(s,k);return out.join(", ");}
QStringList parseIdentifierList(const QString& source,DatabaseKind kind){auto ts=tokens(source,kind);QStringList out;bool expect=true;for(const auto& t:ts){if(t.kind==sql::TokenKind::Comment)fail("字段列表不能包含注释");if(expect){if(t.kind!=sql::TokenKind::Word && t.kind!=sql::TokenKind::Identifier)fail("字段列表请使用名称，多个字段用逗号分隔");out<<unquoteTableIdentifier(t.text,kind);expect=false;}else{if(t.text!=",")fail("字段列表请用逗号分隔");expect=true;}}if(expect && !out.isEmpty())fail("字段列表末尾不能是逗号");return out;}
bool sameTableStructure(const TableDefinition& a,const TableDefinition& b){auto left=a.objects,right=b.objects;auto order=[](const auto& x,const auto& y){return std::tie(x.kind,x.name)<std::tie(y.kind,y.name);};std::sort(left.begin(),left.end(),order);std::sort(right.begin(),right.end(),order);return a.columns==b.columns && left==right &&
    a.node.tableProperties.value("partitionedTable").toBool()==b.node.tableProperties.value("partitionedTable").toBool() &&
    a.node.tableProperties.value("tiDbPrimaryKeyType")==b.node.tableProperties.value("tiDbPrimaryKeyType") &&
    a.cloudberryDistribution == b.cloudberryDistribution && a.goldenDbPlacement == b.goldenDbPlacement && a.goldenDbShardKeys == b.goldenDbShardKeys &&

    a.timescaleTimeColumn == b.timescaleTimeColumn && a.timescaleChunkInterval == b.timescaleChunkInterval &&
    a.goldenDbGroups == b.goldenDbGroups && a.tdSqlLayout == b.tdSqlLayout && a.tdSqlShardKey == b.tdSqlShardKey &&
    std::tie(a.comment,a.primaryKeyName,a.engine,a.charset,a.collation,a.rowFormat,a.tablespace,a.rawSql,a.sqlMode,a.withoutRowid,a.strict)==std::tie(b.comment,b.primaryKeyName,b.engine,b.charset,b.collation,b.rowFormat,b.tablespace,b.rawSql,b.sqlMode,b.withoutRowid,b.strict);}
namespace {
QString storageIdentifier(const QString& name, K kind) {
    const auto max = usesStandardMySqlDialect(kind) ? 64 : usesPostgresCompatibleSql(kind) ? 63 : 128;
    const auto length = usesStandardMySqlDialect(kind) ? name.size() : name.toUtf8().size();
    if (name.trimmed().isEmpty() || length > max ||
        std::any_of(name.cbegin(), name.cend(), [](QChar c) { return c.unicode() < 32 || c.unicode() == 127; }) ||
        (usesStandardMySqlDialect(kind) && (name.contains('/') || name.contains(QChar(92)))))
        fail("请填写有效的表空间名称");
    return tableDdlIdentifier(name, kind);
}
QString action(const QString& s){auto value=s.trimmed().toUpper();if(!QStringList{"NO ACTION","RESTRICT","CASCADE","SET NULL","SET DEFAULT"}.contains(value))fail("外键操作不支持："+s);return value;}
QString teradataForeignKey(const ConnectionProfile& p,const CatalogNode& table,const TableObject& object,bool dropping) {
    name(object.name);
    name(object.referenceTable);
    if (object.columns.isEmpty() || object.columns.size()!=object.referenceColumns.size() ||
        object.onDelete!="NO ACTION" || object.onUpdate!="NO ACTION" || object.deferrable || object.initiallyDeferred)
        fail("Teradata 外键需要对应字段，且使用引擎默认的更新和删除规则。");
    if (!QStringList{"","WITH CHECK OPTION","WITH NO CHECK OPTION"}.contains(object.method))
        fail("无法识别 Teradata 外键检查模式。");
    CatalogNode parent;
    parent.database=object.referenceSchema.isEmpty()?table.database:object.referenceSchema;
    parent.object=object.referenceTable;
    return "CONSTRAINT "+tableDdlIdentifier(object.name,p.driver)+" FOREIGN KEY ("+
        formatIdentifierList(object.columns,p.driver)+") REFERENCES "+
        (dropping || object.method.isEmpty()?QString{}:object.method+" ")+tableDdlName(p,parent)+
        " ("+formatIdentifierList(object.referenceColumns,p.driver)+")";
}
QString constraintSql(const ConnectionProfile& p,const CatalogNode& table,const TableObject& o){const auto k=p.driver;name(o.name);if(k==K::Inceptor && o.kind==TableObjectKind::Check)fail("Inceptor 不支持 CHECK 约束。");if(!o.tablespace.isEmpty())fail("唯一约束的索引表空间请通过专用 SQL 指定");if(k==K::Dameng && damengSystemConstraintName(o.name))fail("修改达梦系统命名的约束时，请填写新的约束名称");if(!o.sql.trimmed().isEmpty()){expression(o.sql,k);return o.sql;}QString out="CONSTRAINT "+tableDdlIdentifier(o.name,k)+" ";
    if (k==K::Teradata && o.kind==TableObjectKind::ForeignKey) return teradataForeignKey(p,table,o,false);
    if ((k==K::Vertica || k==K::Exasol) && o.kind==TableObjectKind::ForeignKey) {
        if (o.columns.isEmpty() || o.columns.size()!=o.referenceColumns.size() ||
            o.onDelete!="NO ACTION" || o.onUpdate!="NO ACTION" || o.deferrable || o.initiallyDeferred)
            fail("请选择相互对应的外键字段及默认更新和删除规则。");
        CatalogNode target;
        target.schema=o.referenceSchema.isEmpty()?table.schema:o.referenceSchema;
        target.object=o.referenceTable;
        return out+"FOREIGN KEY ("+formatIdentifierList(o.columns,k)+") REFERENCES "+tableDdlName(p,target)+
            " ("+formatIdentifierList(o.referenceColumns,k)+")";
    }
    if(o.kind==TableObjectKind::ForeignKey){if(o.columns.isEmpty() || o.columns.size()!=o.referenceColumns.size())fail("外键本地字段与引用字段数量必须相同");name(o.referenceTable);auto n=CatalogNode{};n.object=o.referenceTable;if(mysql(k))n.database=o.referenceSchema.isEmpty() ? table.database : o.referenceSchema;else if(k!=K::SQLite && k!=K::Firebird)n.schema=o.referenceSchema;
        if (k==K::DatabricksSql) n.database=o.referenceDatabase.isEmpty() ? table.database : o.referenceDatabase;
        if (k==K::Snowflake) {
            n.database=o.referenceDatabase.isEmpty() ? table.database : o.referenceDatabase;
            if (n.database!=table.database && n.schema.isEmpty())
                fail("跨数据库外键需要选择引用 Schema。");
            if (table.tableProperties.value("snowflakeHybrid").toBool() && n.database!=table.database)
                fail("混合表外键必须引用同一数据库的表。");
        }
        if (n.schema.isEmpty() && (usesPostgresTableDesignJdbc(k) || k==K::Db2 || k==K::OceanBaseOracle || k==K::Snowflake || k==K::DatabricksSql || usesHiveFieldDdl(k)))
            n.schema=table.schema;
        if (k==K::DuckDb) {
            if (!n.schema.isEmpty() && n.schema.compare(table.schema, Qt::CaseInsensitive)!=0)
                fail("DuckDB 外键必须引用同一 Schema 中的表");
            n.schema=table.schema;
        }out+="FOREIGN KEY ("+formatIdentifierList(o.columns,k)+") REFERENCES "+tableDdlName(p,n)+" ("+formatIdentifierList(o.referenceColumns,k)+")";
        auto del=action(o.onDelete),upd=action(o.onUpdate);
        if (usesHiveFieldDdl(k)) {
            if (del!="NO ACTION" || upd!="NO ACTION" || o.deferrable)
                fail("Hive 外键为信息约束，删除和更新规则固定为 NO ACTION。");
            return out+" DISABLE NOVALIDATE";
        }
        if (k==K::DatabricksSql) {
            if (del!="NO ACTION" || upd!="NO ACTION" || !o.enabled || o.deferrable)
                fail("Databricks 外键是信息约束，删除和更新规则固定为 NO ACTION。");
            return out;
        }
        if(k==K::YashanDb && (del=="RESTRICT" || del=="SET DEFAULT" || upd=="RESTRICT" || upd=="SET DEFAULT"))
            fail("崖山外键支持 NO ACTION、CASCADE 和 SET NULL");
        if(k==K::Dameng && (del=="RESTRICT" || upd=="RESTRICT"))fail("达梦请使用 NO ACTION 代替 RESTRICT");if(usesOracleSql(k)){if(upd!="NO ACTION")fail("Oracle 方言不支持外键 ON UPDATE");if(del!="NO ACTION" && del!="CASCADE" && del!="SET NULL")fail("Oracle 删除规则仅支持 NO ACTION / CASCADE / SET NULL");if(del!="NO ACTION")out+=" ON DELETE "+del;}else{if(mysql(k) && (del=="SET DEFAULT" || upd=="SET DEFAULT"))fail("MySQL / OceanBase 不支持 SET DEFAULT 外键规则");if(k==K::Db2 && (del=="SET DEFAULT" || (upd!="NO ACTION" && upd!="RESTRICT")))
            fail("Db2 的更新规则支持 NO ACTION / RESTRICT，删除规则支持 NO ACTION / RESTRICT / CASCADE / SET NULL");
        if(k==K::Derby && ((upd!="NO ACTION" && upd!="RESTRICT") || del=="SET DEFAULT"))
            fail("Derby 外键更新规则支持 NO ACTION 或 RESTRICT，删除不支持 SET DEFAULT。");
        if(k==K::Firebird && (del=="RESTRICT" || upd=="RESTRICT"))fail("Firebird 请使用 NO ACTION 代替 RESTRICT");
        if(k==K::SQLServer && (del=="RESTRICT" || upd=="RESTRICT"))fail("SQL Server 请使用 NO ACTION 代替 RESTRICT");out+=" ON DELETE "+del+" ON UPDATE "+upd;}
    }else if(o.kind==TableObjectKind::Check){if(o.expression.trimmed().isEmpty())fail("请填写检查表达式");expression(o.expression,k);out+="CHECK ("+o.expression+")";if(usesHiveFieldDdl(k))out+=o.enabled ? " ENABLE NOVALIDATE" : " DISABLE NOVALIDATE";
    }else if(o.kind==TableObjectKind::Index && o.constraint){if(o.expression.isEmpty())fail("唯一约束需要字段");expression("("+o.expression+")",k);out+="UNIQUE ("+o.expression+")";if(usesHiveFieldDdl(k))out+=" DISABLE NOVALIDATE";}else fail("无效的约束类型");
    if ((k==K::Firebird || k==K::Db2 || k==K::Snowflake || usesPostgresTableDesignJdbc(k)) && !o.enabled)
        fail("请通过 SQL 管理该数据库约束的验证或启用状态");
    if (k==K::Derby && !o.enabled) fail("请用原生 SQL 管理未执行约束。");
    if (k==K::HsqlDb && !o.enabled) fail("HyperSQL 不支持逐条禁用关系约束。");
    if (isH2Family(k) && !o.enabled) fail("H2 通过表级引用完整性开关控制外键状态");
    if (k==K::DuckDb && o.kind==TableObjectKind::ForeignKey &&
        (action(o.onDelete)!="NO ACTION" || action(o.onUpdate)!="NO ACTION"))
        fail("DuckDB 外键操作请选择 NO ACTION");
    if(o.deferrable){if(!usesPostgresCatalogDdl(k) && k!=K::YugabyteDb && !usesOracleSql(k) && k!=K::YashanDb && k!=K::Derby && !usesPostgresTableDesignJdbc(k) && k!=K::SQLite)fail("该引擎不支持可延迟约束");out+=" DEFERRABLE";if(o.initiallyDeferred)out+=" INITIALLY DEFERRED";}
    if(mysql(k) && o.kind==TableObjectKind::Check && !o.enabled){if(k==K::MariaDB)fail("MariaDB 不支持逐个禁用 CHECK 约束，请保留启用状态。");out+=" NOT ENFORCED";}if((usesOracleSql(k) || usesSchemaOnlyJdbc(k)) && !o.enabled)out+=" DISABLE";
    return out;
}
void validateObjectSql(const ConnectionProfile& p,const TableDefinition& d,const TableObject& o){auto ts=tokens(o.sql,p.driver);int first=0;while(first<ts.size() && ts[first].kind==sql::TokenKind::Comment)++first;if(first>=ts.size() || ts[first].text.compare("CREATE",Qt::CaseInsensitive)!=0)fail("对象完整定义必须以 CREATE 开始");int start=-1,on=-1;auto word=o.kind==TableObjectKind::Trigger?QString("TRIGGER"):QString("INDEX");for(int i=0;i<ts.size();++i){if(start<0 && ts[i].kind==sql::TokenKind::Word && ts[i].text.compare(word,Qt::CaseInsensitive)==0){start=i+1;continue;}if(start>=0 && ts[i].kind==sql::TokenKind::Word && (ts[i].text.compare("ON",Qt::CaseInsensitive)==0 ||
        (p.driver==K::Firebird && o.kind==TableObjectKind::Trigger && ts[i].text.compare("FOR",Qt::CaseInsensitive)==0))){on=i+1;break;}}if(start<0 || on<0)fail("对象定义需要 CREATE "+word+" … ON 当前表");
    if (p.driver == K::Dameng && o.kind == TableObjectKind::Index) {
        const bool context = start >= 3 && ts[start-2].text.compare("CONTEXT", Qt::CaseInsensitive) == 0;
        if (context != (o.method == "FULLTEXT"))
            fail("达梦全文索引定义需要将索引方法设为 FULLTEXT，并使用 CREATE CONTEXT INDEX。");
        for (int i = on; i + 1 < ts.size(); ++i)
            if (ts[i].kind == sql::TokenKind::Symbol && ts[i].text == ";")
                fail("请填写单条达梦索引定义。");
    }
    auto identity=[&](int i){QStringList parts;if(i+2<ts.size() && ts[i].text.compare("IF",Qt::CaseInsensitive)==0)i+=3;if(i<ts.size() && ts[i].text.compare("ONLY",Qt::CaseInsensitive)==0)++i;while(i<ts.size()){if(ts[i].kind!=sql::TokenKind::Word && ts[i].kind!=sql::TokenKind::Identifier)break;parts<<unquoteTableIdentifier(ts[i++].text,p.driver);if(i>=ts.size() || ts[i].text!=".")break;++i;}return parts;};auto name=identity(start),table=identity(on);if(name.isEmpty() || name.last()!=o.name)fail("完整定义中的对象名称必须与名称列一致："+o.name);if(table.isEmpty() || table.last()!=d.node.object)fail("完整定义的 ON 目标必须是当前表："+d.node.object);auto schema=mysql(p.driver)?d.node.database:d.node.schema;if(table.size()>1 && !schema.isEmpty() && table[table.size()-2]!=schema)fail("完整定义的数据库 / Schema 与当前表不一致");if((usesGaussJdbc(p.driver) || usesPostgresTableDesignJdbc(p.driver) || p.driver==K::OceanBaseOracle || p.driver==K::Db2) && !schema.isEmpty() && table.size()!=2)
        fail("完整定义中的目标表名需要带 Schema");
    if ((isDistributedPostgres(p.driver) || p.driver==K::KwDb) && table.size()>2) {
        const auto database=d.node.database.isEmpty() ? p.database : d.node.database;
        if (table.size()!=3 || database.isEmpty() || table.front()!=database)
            fail("完整定义的数据库与当前表不一致");
    }
    if(usesPostgresTableDesignJdbc(p.driver) && name.size()>1 &&
        (name.size()!=2 || name.front()!=schema))
        fail("请在完整定义中使用当前 Schema 下的索引名称");
    if((p.driver==K::OceanBaseOracle || p.driver==K::Db2) && (name.size()!=2 || name.front()!=schema))
        fail("请在完整定义中指定当前 Schema 下的对象");
    if(p.driver==K::Firebird && (name.size()!=1 || table.size()!=1))
        fail("Firebird 表和表附属对象使用不带 Schema 的名称");
    if(p.driver==K::Dameng && (name.size()>2 || (name.size()==2 && name.front()!=schema) || table.size()>2))fail("完整定义的对象和表必须位于当前 Schema");}
void validateTiDbIndexSql(const ConnectionProfile &profile, const TableDefinition &definition,
                        const QString &statement) {
    namespace sc = sql::compiler;
    constexpr auto dialect = sc::Dialect::TiDB;
    sc::LanguageOptions options;
    options.setServerVersions(compilerServerVersions(profile.driver, profile.version,
                                                      profile.detectedVersion, profile.serverVersion));
    const auto modes = definition.sqlMode.split(',');
    options.mysqlNoBackslashEscapes = true; // The table change service sets this for generated DDL.
    options.mysqlAnsiQuotes = modes.contains("ANSI_QUOTES");
    const auto database = (definition.node.database.isEmpty() ? profile.database : definition.node.database).toStdString();
    sc::MemoryCatalog catalog;
    sc::TableDefinition table;
    table.database = table.schema = database;
    table.name = definition.node.object.toStdString();
    for (const auto &column : definition.columns) {
        sc::ColumnDefinition field{column.name.toStdString()};
        if (const auto type = sc::catalogTypeFromText(dialect, column.type.toStdString())) {
            field.type = sc::valueCategory(*type);
            field.sqlType = std::make_shared<const sc::SqlType>(*type);
        }
        table.columns.push_back(std::move(field));
    }
    catalog.tables.push_back(std::move(table));
    const auto checked = sc::compile(dialect, statement.toStdString(), options,
        definition.columns.isEmpty() ? nullptr : &catalog, {database, database, dialect});
    if (!checked->ok()) fail(QString::fromStdString(checked->diagnostics.front().message));
    if (checked->model.roots.size() != 1) fail("请填写单个 TiDB 索引定义。");
}
QString snowflakeIndexSql(const ConnectionProfile& p,const TableDefinition& d,const TableObject& o,bool replace=false) {
    const auto kind=p.driver;
    if (!d.node.tableProperties.value("snowflakeHybrid").toBool())
        fail("此索引编辑器适用于 Snowflake 混合表。");
    if (o.unique || !o.enabled || !o.method.isEmpty() || !o.predicate.isEmpty() || !o.sql.isEmpty() ||
        !o.comment.isEmpty() || !o.tablespace.isEmpty())
        fail("Snowflake 混合表的次级索引支持字段和 INCLUDE 列。");
    const auto fields=parseIdentifierList(o.expression);
    if (fields.isEmpty()) fail("请选择索引字段。");
    QSet<QString> seen;
    for (const auto& field:fields+o.referenceColumns) {
        if (seen.contains(field) || std::none_of(d.columns.cbegin(),d.columns.cend(),[&](const auto& column) {
            return column.name==field;
        })) fail("索引与 INCLUDE 列必须是不同的现有字段。");
        seen.insert(field);
    }
    return QString(replace ? "CREATE OR REPLACE INDEX " : "CREATE INDEX ")+tableDdlIdentifier(o.name,kind)+
        " ON "+tableDdlName(p,d.node)+" ("+formatIdentifierList(fields,kind)+")"+
        (o.referenceColumns.isEmpty() ? QString{} : " INCLUDE ("+formatIdentifierList(o.referenceColumns,kind)+")");
}
QString indexSql(const ConnectionProfile& p,const TableDefinition& d,const TableObject& o){auto k=p.driver;name(o.name);
    if (k==K::Teradata) {
        if ((!o.method.isEmpty() && o.method!="SECONDARY") || !o.enabled || !o.predicate.isEmpty() || !o.sql.isEmpty())
            fail("请选择 Teradata 标准二级索引。");
        const auto columns=parseIdentifierList(o.expression,k);
        if (columns.isEmpty() || columns.size()>64) fail("二级索引需要 1 至 64 个字段。");
        const auto names=columnOrder(d);
        for (const auto& column:columns)
            if (!names.contains(column,Qt::CaseInsensitive)) fail("索引字段不存在："+column);
        return QString(o.unique?"CREATE UNIQUE INDEX ":"CREATE INDEX ")+tableDdlIdentifier(o.name,k)+
            " ("+formatIdentifierList(columns,k)+") ON "+tableDdlName(p,d.node);
    }
    if (k==K::ArgoDb) {
        if (d.engine!="HOLODESK" || !argoRowKey(d).isEmpty() ||
            std::any_of(d.columns.cbegin(),d.columns.cend(),[](const auto& field) {return field.primaryKey>0;}))
            fail("ArgoDB 细粒度索引适用于非 Rowkey 的 Holodesk 表。");
        if (o.unique || o.constraint || !o.enabled || !o.predicate.isEmpty() || !o.sql.isEmpty())
            fail("细粒度索引由一个 Holodesk 字段标识。");
        const auto fields=parseIdentifierList(o.expression,k);
        if (fields.size()!=1) fail("请为 ArgoDB 细粒度索引选择一个字段。");
        const auto field=std::find_if(d.columns.cbegin(),d.columns.cend(),[&](const auto& column) {
            return column.name==fields.front();
        });
        if (field==d.columns.cend() || QStringList{"BLOB","CLOB"}.contains(field->type.toUpper()))
            fail("请选择支持细粒度索引的现有字段。");
        return "ALTER TABLE "+tableDdlName(p,d.node)+" ADD FINE-GRAINED INDEX ("+tableDdlIdentifier(field->name,k)+")";
    }
    if (k==K::Inceptor) {
        if (!QStringList{"HYPERBASE","HYPERDRIVE"}.contains(d.engine))
            fail("请选择支持全局索引的 Inceptor Hyperbase 或 Hyperdrive 表。");
        if (o.unique || o.constraint || !o.enabled || !o.predicate.isEmpty() || !o.sql.isEmpty() ||
            (!o.method.isEmpty() && o.method.compare("GLOBAL",Qt::CaseInsensitive)!=0))
            fail("此入口使用 Inceptor 原生全局索引。");
        QStringList fields;
        for (const auto& part:o.expression.split(',',Qt::SkipEmptyParts)) {
            static const QRegularExpression fieldWithLength(
                R"(^\s*(\x60(?:\x60\x60|[^\x60])+\x60|[\p{L}_][\p{L}\p{N}_$]*)\s*(?:\(\s*(\d+)\s*\))?\s*$)");
            const auto match=fieldWithLength.match(part);
            if (!match.hasMatch()) fail("请选择索引字段，可使用 字段(长度) 指定段长度。");
            auto identifier=match.captured(1);
            const auto marker=QChar(0x60);
            if (identifier.startsWith(marker))
                identifier=identifier.mid(1,identifier.size()-2).replace(QString(2,marker),QString(marker));
            const auto found=std::find_if(d.columns.cbegin(),d.columns.cend(),[&](const auto& column){
                return column.name.compare(identifier,Qt::CaseInsensitive)==0;
            });
            if (found==d.columns.cend() || found==d.columns.cbegin())
                fail("全局索引需要现有非行键字段。");
            const auto quoted=tableDdlIdentifier(found->name,k);
            const auto length=match.captured(2).toInt();
            if (d.engine=="HYPERBASE" || found->type.toUpper().startsWith("STRING") || !match.captured(2).isEmpty()) {
                if (length<1 || length>65535) fail("请为该索引字段指定有效的段长度。");
            }
            if (std::any_of(fields.cbegin(),fields.cend(),[&](const auto& present){
                return present==quoted || present.startsWith(quoted+'(');
            })) fail("索引字段重复。");
            fields<<quoted+(length>0 ? '('+QString::number(length)+')' : QString{});
        }
        if (fields.isEmpty()) fail("请选择至少一个索引字段。");
        return "CREATE GLOBAL INDEX "+tableDdlIdentifier(o.name,k)+" ON "+tableDdlName(p,d.node)+
            " ("+fields.join(", ")+")";
    }
    if (k==K::HsqlDb && o.sql.trimmed().isEmpty()) {
        if (!o.method.isEmpty() || !o.predicate.isEmpty() || !o.tablespace.isEmpty())
            fail("HyperSQL 普通索引需要明确的字段列表。");
        const auto fields=parseIdentifierList(o.expression,k);
        if (fields.isEmpty() || std::any_of(fields.cbegin(),fields.cend(),[&](const auto& name) {
            return std::none_of(d.columns.cbegin(),d.columns.cend(),[&](const auto& field) { return field.name==name; });
        })) fail("请选择 HyperSQL 表中的字段。");
        return QString(o.unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ")+qualifiedObject(p,d.node,o.name)+
            " ON "+tableDdlName(p,d.node)+" ("+formatIdentifierList(fields,k)+")";
    }
    if (k==K::Hive) fail("Hive 3 及以上没有独立关系索引。");
    if (k==K::DatabricksSql) fail("Databricks 通过液态聚簇或 ZORDER 组织表数据。");
    if (k==K::Snowflake) return snowflakeIndexSql(p,d,o);
    if (k==K::SapHana) {
        if (!o.predicate.isEmpty() || !o.sql.isEmpty())
            fail("请输入 SAP HANA 普通索引的字段列表。");
        QStringList fields;
        for (const auto& field : parseIdentifierList(o.expression,k)) fields<<tableDdlIdentifier(field,k);
        if (fields.isEmpty()) fail("请选择索引字段。");
        const auto method=o.method.trimmed().toUpper();
        const QStringList allowed{"","BTREE","BTREE_UNIQUE","INVERTED VALUE","INVERTED VALUE UNIQUE"};
        if (!allowed.contains(method)) fail("所选索引类型需要使用原生 SQL。");
        const auto renderedMethod=method.startsWith("BTREE")?" BTREE":
            method.startsWith("INVERTED")?" INVERTED VALUE":"";
        return QString(o.unique?"CREATE UNIQUE":"CREATE")+renderedMethod+" INDEX "+qualifiedObject(p,d.node,o.name)+
            " ON "+tableDdlName(p,d.node)+" ("+fields.join(", ")+")";
    }
    if(!o.sql.trimmed().isEmpty()){
        if (o.originalName.isEmpty() && !o.tablespace.isEmpty())
            fail("使用完整索引定义时，请在 SQL 中指定表空间");
        validateObjectSql(p,d,o);return o.sql.trimmed();
    }if(o.expression.trimmed().isEmpty())fail("请填写索引字段或表达式");expression("("+o.expression+")",k);if(k!=K::TiDB && !o.predicate.trimmed().isEmpty())expression(o.predicate,k);
    auto method=o.method.trimmed().toUpper();
    if(k==K::DuckDb && method=="ART")method.clear();if(k==K::Dameng && method=="FUNCTION-BASED NORMAL")method.clear();if(!method.isEmpty() && !QRegularExpression("^[A-Z][A-Z0-9_]*$").match(method).hasMatch())fail("索引方法格式无效");
    auto index=tableDdlIdentifier(o.name,k);if(k==K::SQLite || usesOracleSql(k) || usesSchemaOnlyJdbc(k) || isH2Family(k) || k==K::Db2 || k==K::Derby)index=qualifiedObject(p,d.node,o.name);
    auto table=tableDdlName(p,d.node);if(k==K::SQLite)table=tableDdlIdentifier(d.node.object,k);
    if (k == K::Dameng && method == "FULLTEXT") {
        const auto fields = parseIdentifierList(o.expression);
        if (fields.size() != 1 || o.unique || !o.predicate.isEmpty())
            fail("达梦全文索引需要一个文本字段。");
        return "CREATE CONTEXT INDEX " + index + " ON " + table + " (" +
               tableDdlIdentifier(fields.front(), k) + ") SYNC";
    }
    QString out="CREATE "+QString(o.unique?"UNIQUE ":"");
    if(k==K::CockroachDb && (method=="GIN" || method=="INVERTED")) {
        if(o.unique)fail("CockroachDB 倒排索引不能设为 UNIQUE");
        out+="INVERTED ";
        method.clear();
    }
    if(k==K::Firebird && !method.isEmpty()) {
        if(method!="ASCENDING" && method!="DESCENDING")fail("Firebird 索引方向请选择 ASCENDING 或 DESCENDING");
        out+=method+" ";
        method.clear();
    }
    if(mysql(k) && (method=="FULLTEXT" || method=="SPATIAL")){if(o.unique)fail("FULLTEXT / SPATIAL 索引不能为 UNIQUE");out+=method+" ";method.clear();}
    if (k == K::GoldenDb && method == "GLOBAL") {
        if (o.unique || !o.predicate.isEmpty() || !o.tablespace.isEmpty() || !o.comment.isEmpty())
            fail("包含唯一性或额外选项的全局索引请用完整原生 SQL 创建。");
        out += "GLOBAL ";
        method.clear();
    }
    if(k==K::SQLServer && (method=="CLUSTERED" || method=="NONCLUSTERED"))out+=method+" ";
    out+="INDEX "+index+" ON "+table;
    if((quesail::usesNativePostgres(k) || usesGaussJdbc(k) || usesPostgresTableDesignJdbc(k)) && !method.isEmpty())out+=" USING "+method;
    else if(!mysql(k) && !method.isEmpty() && method!="BTREE" && method!="NORMAL" && method!="NONCLUSTERED" && method!="CLUSTERED")fail("该引擎不支持索引方法："+method);
    if (k==K::Firebird) {
        QStringList fields;
        try { fields=parseIdentifierList(o.expression); }
        catch (const std::runtime_error&) { expression(o.expression,k); }
        out+=(fields.isEmpty() ? " COMPUTED BY (" : " (")+o.expression+")";
    } else {
        out+=" ("+o.expression+")";
    }
    if(mysql(k) && !method.isEmpty())out+=" USING "+method;
    if (!o.tablespace.isEmpty()) {
        if (!supportsIndexTablespace(k)) fail("该数据库的索引设计器不支持指定独立表空间");
        if (k==K::Db2) {
            if (!d.node.tableProperties.value("db2PartitionedTable").toBool() || !o.originalName.isEmpty())
                fail("Db2 仅允许在分区表上创建非分区索引时指定单独的表空间。");
            out += " NOT PARTITIONED IN " + storageIdentifier(o.tablespace,k);
        } else out += " TABLESPACE " + storageIdentifier(o.tablespace, k);
    }
    if(!o.predicate.trimmed().isEmpty()){if(k!=K::SQLite && !usesNativePostgres(k) && !usesGaussJdbc(k) && k!=K::Firebird && !usesPostgresTableDesignJdbc(k) && k!=K::SQLServer && k!=K::TiDB)fail("该引擎不支持筛选索引");out+=" WHERE "+o.predicate;}
    if ((k == K::TiDB || k == K::OceanBase || k == K::PolarDbMySql || k == K::PolarDbXStandard || k == K::GreatSql) && !o.enabled) out += " INVISIBLE";
    if (mysql(k) && !o.comment.isEmpty()) out += " COMMENT " + ddlLiteral(o.comment, k);
    if (k == K::TiDB) validateTiDbIndexSql(p, d, out);
    return out;
}
QString dropObject(const ConnectionProfile& p,const TableDefinition& d,const TableObject& o){auto k=p.driver;auto table=tableDdlName(p,d.node);auto n=tableDdlIdentifier(o.name,k);
    if (k==K::Teradata && o.kind==TableObjectKind::ForeignKey)
        return "ALTER TABLE "+table+" DROP "+teradataForeignKey(p,d.node,o,true);
    if(o.kind==TableObjectKind::Index && !o.constraint){
        if (k==K::Teradata) return "DROP INDEX "+n+" ON "+table;
        if (k==K::Snowflake) return "DROP INDEX "+table+"."+n;
        if (k==K::Inceptor) return "DROP INDEX "+n+" ON "+table;
        if (k==K::ArgoDb) {
            if (o.method!="FINE-GRAINED" || o.columns.size()!=1)
                fail("请重新读取 ArgoDB 细粒度索引的字段身份。");
            return "ALTER TABLE "+table+" DROP FINE-GRAINED INDEX ("+tableDdlIdentifier(o.columns.front(),k)+")";
        }
        if (k == K::Dameng && o.method == "FULLTEXT")
            return "DROP CONTEXT INDEX " + qualifiedObject(p,d.node,o.name) + " ON " + table;
        if(k==K::CockroachDb || k==K::KwDb)return "DROP INDEX "+table+"@"+n;
        if(mysql(k) || k==K::SQLServer)return "DROP INDEX "+n+" ON "+table;return "DROP INDEX "+qualifiedObject(p,d.node,o.name);}
    if((k==K::CockroachDb || k==K::KwDb) && o.kind==TableObjectKind::Index && o.constraint)
        return "DROP INDEX "+table+"@"+n+" CASCADE";
    if(o.kind==TableObjectKind::Trigger){if(quesail::usesNativePostgres(k))return "DROP TRIGGER "+n+" ON "+table;return "DROP TRIGGER "+qualifiedObject(p,d.node,o.name);}
    return "ALTER TABLE "+table+" DROP "+QString(mysql(k)?o.kind==TableObjectKind::ForeignKey?"FOREIGN KEY ":o.kind==TableObjectKind::Check?(k==K::MariaDB || k==K::TiDB?"CONSTRAINT ":"CHECK "):"INDEX ":"CONSTRAINT ")+n+
        (k==K::Snowflake ? " RESTRICT" : "");
}
bool stateOnly(const TableObject& old,const TableObject& current){if(old.enabled==current.enabled)return false;auto compare=current;compare.enabled=old.enabled;return compare==old;}
bool canStageTiDbIndex(const TableObject &old, const TableObject &replacement) {
    return old.kind == TableObjectKind::Index && !old.constraint && !replacement.constraint &&
        old.sql.isEmpty() && replacement.sql.isEmpty() &&
        old.protectedReason.isEmpty() && replacement.protectedReason.isEmpty();
}
QStringList stageTiDbIndex(const ConnectionProfile &profile, const TableDefinition &definition,
                           const TableObject &old, const TableObject &replacement) {
    const auto table = tableDdlName(profile, definition.node);
    const auto rename = [&](const QString &from, const QString &to) {
        return "ALTER TABLE " + table + " RENAME INDEX " + tableDdlIdentifier(from, K::TiDB) +
            " TO " + tableDdlIdentifier(to, K::TiDB);
    };
    auto sameDefinition = replacement;
    sameDefinition.name = old.name;
    if (sameDefinition == old) return {rename(old.name, replacement.name)};
    if (old.name.compare(replacement.name, Qt::CaseInsensitive) != 0)
        return {indexSql(profile, definition, replacement), dropObject(profile, definition, old)};
    const auto desired = indexSql(profile, definition, replacement);
    const auto suffix = QString::fromLatin1(QCryptographicHash::hash(desired.toUtf8(), QCryptographicHash::Sha256)
                                               .toHex().left(20));
    auto candidate = replacement;
    auto retained = old;
    candidate.name = "quesail_index_" + suffix;
    retained.name = "quesail_retired_" + suffix;
    return {indexSql(profile, definition, candidate), rename(old.name, retained.name),
            rename(candidate.name, replacement.name), dropObject(profile, definition, retained)};
}
bool canStageTiDbConstraint(const TableObject &old, const TableObject &replacement) {
    return (old.kind == TableObjectKind::ForeignKey || old.kind == TableObjectKind::Check) &&
        old.sql.isEmpty() && replacement.sql.isEmpty() &&
        old.protectedReason.isEmpty() && replacement.protectedReason.isEmpty();
}

QStringList stageTiDbConstraint(const ConnectionProfile &profile, const TableDefinition &definition,
                                const TableObject &old, const TableObject &replacement) {
    const auto table = tableDdlName(profile, definition.node);
    const auto prefix = "ALTER TABLE " + table + " ";
    const auto add = [&](const TableObject &constraint) {
        return "ADD " + constraintSql(profile,definition.node,constraint);
    };
    const auto replace = [&](const TableObject &from, const TableObject &to) -> QStringList {
        const auto drop = dropObject(profile,definition,from);
        if (replacement.kind == TableObjectKind::ForeignKey)
            return {drop + ", " + add(to)};
        // TiDB permits only one CHECK constraint action at a time. Validate
        // the new expression before dropping the old constraint.
        return {prefix + add(to), drop};
    };
    if (old.name.compare(replacement.name, Qt::CaseInsensitive) != 0)
        return replace(old,replacement);

    const auto key = (table + ' ' + add(replacement)).toUtf8();
    const auto suffix = QCryptographicHash::hash(key,QCryptographicHash::Sha256).toHex().left(16);
    auto temporary = replacement;
    temporary.name = "quesail_constraint_" + QString::fromLatin1(suffix);
    return replace(old,temporary) + replace(temporary,replacement);
}
QString stateSql(const ConnectionProfile& p,const TableDefinition& d,const TableObject& o){auto k=p.driver;auto table=tableDdlName(p,d.node),name=tableDdlIdentifier(o.name,k);if(o.kind==TableObjectKind::Trigger){if(quesail::usesNativePostgres(k))return "ALTER TABLE "+table+(o.enabled?" ENABLE TRIGGER ":" DISABLE TRIGGER ")+name;if(usesOracleSql(k) || usesSchemaOnlyJdbc(k))return "ALTER TRIGGER "+qualifiedObject(p,d.node,o.name)+(o.enabled?" ENABLE":" DISABLE");if(k==K::SQLServer)return QString(o.enabled?"ENABLE":"DISABLE")+" TRIGGER "+qualifiedObject(p,d.node,o.name)+" ON "+table;
        if(k==K::GreatSql)return "ALTER TRIGGER "+qualifiedObject(p,d.node,o.name)+(o.enabled?" ENABLE":" DISABLE");
        if(k==K::Firebird)return "ALTER TRIGGER "+name+(o.enabled?" ACTIVE":" INACTIVE");
    }
    if (k==K::Firebird && o.kind==TableObjectKind::Index && !o.constraint)
        return "ALTER INDEX " + name + (o.enabled ? " ACTIVE" : " INACTIVE");
    if ((k == K::TiDB || k == K::OceanBase || k == K::PolarDbMySql || k == K::PolarDbXStandard || k == K::GreatSql) && o.kind == TableObjectKind::Index &&
        !o.constraint && o.protectedReason.isEmpty())
        return "ALTER TABLE " + table + " ALTER INDEX " + name + (o.enabled ? " VISIBLE" : " INVISIBLE");
    if (k==K::Vertica && o.kind==TableObjectKind::Check)
        return "ALTER TABLE "+table+" ALTER CONSTRAINT "+name+(o.enabled?" ENABLED":" DISABLED");
    if((o.kind==TableObjectKind::Check || o.kind==TableObjectKind::ForeignKey) && !o.constraint){if(quesail::usesNativePostgres(k) && o.enabled)return "ALTER TABLE "+table+" VALIDATE CONSTRAINT "+name;if(usesSchemaOnlyJdbc(k))return "ALTER TABLE "+table+(o.enabled?" ENABLE CONSTRAINT ":" DISABLE CONSTRAINT ")+name;if(usesOracleSql(k))return "ALTER TABLE "+table+(o.enabled?" ENABLE VALIDATE CONSTRAINT ":" DISABLE CONSTRAINT ")+name;if(k==K::SQLServer)return "ALTER TABLE "+table+(o.enabled?" WITH CHECK CHECK CONSTRAINT ":" NOCHECK CONSTRAINT ")+name;if(mysql(k) && o.kind==TableObjectKind::Check){if(k==K::MariaDB)fail("MariaDB 不支持逐个启停 CHECK 约束。");return "ALTER TABLE "+table+(k==K::TiDB?" ALTER CONSTRAINT ":" ALTER CHECK ")+name+(o.enabled?" ENFORCED":" NOT ENFORCED");}}return {};}
bool renamedOceanBaseIndex(const TableObject& old, const TableObject& current, K kind) {
    if ((!isOceanBase(kind) && kind != K::PolarDbMySql && kind != K::PolarDbXStandard && kind != K::GreatSql) || old.kind!=TableObjectKind::Index || old.constraint ||
        !old.protectedReason.isEmpty() || !old.sql.isEmpty() || old.name==current.name)
        return false;
    auto comparison=current;
    comparison.name=old.name;
    return comparison==old;
}
bool canStageDistributedObject(const TableObject& old,const TableObject& current) {
    if (old.constraint!=current.constraint || old.kind==TableObjectKind::Trigger ||
        !old.enabled || !current.enabled)
        return false;
    return old.sql.isEmpty() && current.sql.isEmpty() &&
        old.protectedReason.isEmpty() && current.protectedReason.isEmpty();
}

QString qualifiedIndex(const ConnectionProfile& profile,const CatalogNode& node,const QString& name) {
    return profile.driver==K::CockroachDb
        ? tableDdlName(profile,node)+"@"+tableDdlIdentifier(name,profile.driver)
        : qualifiedObject(profile,node,name);
}

// These engines may commit each DDL statement. Validate and build the replacement before retiring the old object.
QStringList stageDistributedObject(const ConnectionProfile& profile,const TableDefinition& definition,
                                   const TableObject& old,const TableObject& replacement) {
    const auto k=profile.driver;
    const auto table=tableDdlName(profile,definition.node);
    const bool index=replacement.kind==TableObjectKind::Index && !replacement.constraint;
    const auto create=[&](const TableObject& object) -> QStringList {
        if (!index) return {"ALTER TABLE "+table+" ADD "+constraintSql(profile,definition.node,object)};
        QStringList statements{indexSql(profile,definition,object)};
        if (!object.comment.isEmpty())
            statements<<"COMMENT ON INDEX "+qualifiedIndex(profile,definition.node,object.name)+" IS "+ddlLiteral(object.comment,k);
        return statements;
    };
    const auto rename=[&](const QString& from,const QString& to) {
        const bool renameIndex=index || (k==K::CockroachDb && replacement.constraint);
        const auto prefix=renameIndex ? "ALTER INDEX "+qualifiedIndex(profile,definition.node,from)
            : "ALTER TABLE "+table+" RENAME CONSTRAINT "+tableDdlIdentifier(from,k);
        return prefix+(renameIndex?" RENAME TO ":" TO ")+tableDdlIdentifier(to,k);
    };
    auto renamed=replacement;
    renamed.name=old.name;
    if (renamed==old) return {rename(old.name,replacement.name)};
    if (old.name!=replacement.name) return create(replacement)+QStringList{dropObject(profile,definition,old)};

    const auto suffix=QString::fromLatin1(QCryptographicHash::hash(create(replacement).join('\n').toUtf8(),
                                                                QCryptographicHash::Sha256).toHex().left(18));
    auto pending=replacement;
    auto retired=old;
    pending.name="quesail_new_"+suffix;
    retired.name="quesail_old_"+suffix;
    return create(pending)+QStringList{rename(old.name,retired.name),rename(pending.name,replacement.name),
                                      dropObject(profile,definition,retired)};
}
bool commentOnly(const TableObject& old, const TableObject& current, K kind) {
    if (current.kind!=TableObjectKind::Index || current.constraint || !old.protectedReason.isEmpty() ||
        old.comment==current.comment)
        return false;
    if (!usesPostgresTableDesignJdbc(kind) && !isDistributedPostgres(kind) && kind!=K::Db2 && kind!=K::Firebird)
        return false;
    auto comparison=current;
    comparison.comment=old.comment;
    return comparison==old;
}
bool changingIndexTablespace(const TableObject& previous, const TableObject& requested, K driver) {
    if (requested.kind != TableObjectKind::Index || previous.tablespace == requested.tablespace)
        return false;
    if (!supportsIndexTablespace(driver) || previous.constraint || !previous.tablespaceMovable ||
        !previous.protectedReason.isEmpty())
        fail("请通过专用 SQL 管理此索引的表空间");
    auto definition = requested;
    definition.tablespace = previous.tablespace;
    if (definition != previous)
        fail("请先单独保存索引的表空间变更");
    return true;
}
bool changed(const TableObject& old,const TableDefinition& after){auto it=std::find_if(after.objects.begin(),after.objects.end(),[&](const auto& o){return o.kind==old.kind && o.originalName==old.name;});return it==after.objects.end() || *it!=old;}
bool snowflakeReplacesObject(const TableObject& old,const TableObject& replacement) {
    if (old.kind==TableObjectKind::Index && !old.constraint) return old.name==replacement.name;
    auto renamed=replacement;
    renamed.name=old.name;
    return old==renamed;
}
}
QStringList tableConstraints(const ConnectionProfile& p,const TableDefinition& d){QStringList out;QSet<QString> names;for(const auto& o:d.objects){auto key=o.name.toCaseFolded();if(o.kind==TableObjectKind::ForeignKey || o.kind==TableObjectKind::Check || o.constraint){if(!o.enabled && (quesail::usesNativePostgres(p.driver) || p.driver==K::SQLServer))continue;if(names.contains(key))fail("表约束名称重复："+o.name);names.insert(key);if((p.driver!=K::DatabricksSql && !usesSparkObjectDialect(p.driver)) || o.kind!=TableObjectKind::Check) {
        auto clause=constraintSql(p,d.node,o);
        if (p.driver==K::Vertica && o.kind==TableObjectKind::Check) clause+=o.enabled?" ENABLED":" DISABLED";
        if (p.driver==K::Exasol && o.kind==TableObjectKind::ForeignKey) clause+=o.enabled?" ENABLE":" DISABLE";
        out<<clause;
    }}}return out;}
QStringList tableObjectDrops(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after){
    QStringList out;
    auto objects=before.objects;
    std::stable_sort(objects.begin(),objects.end(),[](const auto& a,const auto& b){
        auto priority=[](const auto& o){return o.kind==TableObjectKind::ForeignKey?0:o.kind==TableObjectKind::Check?1:o.kind==TableObjectKind::Trigger?2:3;};
        return priority(a)<priority(b);
    });
    const bool stageIndexes = p.driver == K::TiDB && before.columns == after.columns;
    const bool stageDistributed = isDistributedPostgres(p.driver) && before.columns==after.columns;
    for (const auto &object : objects) {
        if (!changed(object, after)) continue;
        const auto current = std::find_if(after.objects.begin(), after.objects.end(),
            [&](const auto &entry) { return entry.kind == object.kind && entry.originalName == object.name; });
        if (current != after.objects.end() &&
            (changingIndexTablespace(object, *current, p.driver) ||
             (stateOnly(object, *current) && !stateSql(p, after, *current).isEmpty()) ||
             commentOnly(object, *current, p.driver) ||
             (p.driver==K::Teradata && object.kind==TableObjectKind::Check &&
                 object.name==current->name && object.protectedReason.isEmpty()) ||
             renamedOceanBaseIndex(object, *current, p.driver) ||
             (usesTranswarpWarehouse(p.driver) && object.kind==TableObjectKind::Index && !object.constraint && !current->constraint) ||
             (stageDistributed && canStageDistributedObject(object,*current)) ||
             (p.driver==K::Snowflake && object.protectedReason.isEmpty() && snowflakeReplacesObject(object,*current)) ||
             (stageIndexes && (canStageTiDbIndex(object,*current) ||
                               canStageTiDbConstraint(object,*current))))) continue;
        if (!object.protectedReason.isEmpty()) fail(object.protectedReason);
        if (p.driver == K::SQLite && (object.kind == TableObjectKind::ForeignKey ||
                                    object.kind == TableObjectKind::Check || object.constraint)) continue;
        out << dropObject(p, before, object);
    }
    return out;
}
QStringList tableObjectCreates(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after){QStringList out;auto k=p.driver;auto table=tableDdlName(p,after.node);QSet<QString> names;
    auto objects = after.objects;
    if (usesPostgresTableDesignJdbc(k) || k==K::Db2 || k==K::Firebird || k==K::OceanBaseOracle)
        std::stable_partition(objects.begin(), objects.end(), [](const auto& o){return o.constraint;});
    for(const auto& o:objects){name(o.name);auto key=tableObjectKindKey(o.kind)+":"+
        (usesPostgresTableDesignJdbc(k) || k==K::Db2 || k==K::Firebird || k==K::OceanBaseOracle ? o.name : o.name.toCaseFolded());if(names.contains(key))fail("对象名称重复："+o.name);names.insert(key);auto old=std::find_if(before.objects.begin(),before.objects.end(),[&](const auto& a){return a.kind==o.kind && a.name==o.originalName;});if(old!=before.objects.end() && *old==o)continue;
        if (old != before.objects.end() && changingIndexTablespace(*old, o, k)) {
            out << "ALTER INDEX " + qualifiedIndex(p, after.node, o.name) +
                (k == K::Oracle ? " REBUILD TABLESPACE " :
                 k == K::OceanBaseOracle ? " TABLESPACE " : " SET TABLESPACE ") +
                storageIdentifier(o.tablespace, k);
            continue;
        }
        if (old!=before.objects.end() && renamedOceanBaseIndex(*old,o,k)) {
            if (isMySqlFamily(k))
                out << "ALTER TABLE " + table + " RENAME INDEX " + tableDdlIdentifier(old->name,k) +
                    " TO " + tableDdlIdentifier(o.name,k);
            else
                out << "ALTER INDEX " + qualifiedObject(p,after.node,old->name) + " RENAME TO " +
                    tableDdlIdentifier(o.name,k);
            continue;
        }
        if (old!=before.objects.end() && commentOnly(*old,o,k)) {
            out<<"COMMENT ON INDEX "+qualifiedIndex(p,after.node,o.name)+" IS "+
                (o.comment.isEmpty() && k!=K::Db2 ? QString("NULL") : ddlLiteral(o.comment,k));
            continue;
        }
        if(old!=before.objects.end() && stateOnly(*old,o)){auto statement=stateSql(p,after,o);if(!statement.isEmpty()){out<<statement;continue;}}if(!o.protectedReason.isEmpty())fail(o.protectedReason);
        if (k==K::Teradata && old!=before.objects.end() && o.kind==TableObjectKind::Check && old->name==o.name) {
            if (o.expression.trimmed().isEmpty()) fail("请填写检查表达式。");
            expression(o.expression,k);
            out<<"ALTER TABLE "+table+" MODIFY CONSTRAINT "+tableDdlIdentifier(o.name,k)+" CHECK ("+o.expression+")";
            continue;
        }
        if (k==K::Snowflake && old!=before.objects.end() && snowflakeReplacesObject(*old,o)) {
            if (o.kind==TableObjectKind::Index && !o.constraint) out<<snowflakeIndexSql(p,after,o,true);
            else out<<"ALTER TABLE "+table+" RENAME CONSTRAINT "+tableDdlIdentifier(old->name,k)+" TO "+tableDdlIdentifier(o.name,k);
            continue;
        }
        if (k==K::Snowflake && o.kind==TableObjectKind::Check && before.exists &&
            before.node.tableProperties.value("snowflakeHybrid").toBool())
            fail("已有混合表上的 CHECK 约束只能重命名或删除。");
        if (isDistributedPostgres(k) && old!=before.objects.end() && before.columns==after.columns &&
            canStageDistributedObject(*old,o)) {
            out<<stageDistributedObject(p,after,*old,o);
            continue;
        }
        if (k == K::TiDB && old != before.objects.end() && before.columns == after.columns && canStageTiDbIndex(*old, o)) {
            out << stageTiDbIndex(p, after, *old, o);
            continue;
        }
        if (k == K::TiDB && old != before.objects.end() && before.columns == after.columns &&
            canStageTiDbConstraint(*old,o)) {
            out << stageTiDbConstraint(p,after,*old,o);
            continue;
        }
        if(o.kind==TableObjectKind::Index && !o.constraint){
            if (k==K::Inceptor && old!=before.objects.end()) {
                if (!old->protectedReason.isEmpty()) fail(old->protectedReason);
                if (!old->name.compare(o.name,Qt::CaseInsensitive))
                    fail("编辑 Inceptor 全局索引时请为替代索引指定新名称。");
                out<<indexSql(p,after,o)<<dropObject(p,before,*old);
                continue;
            }
            if (k==K::ArgoDb && old!=before.objects.end()) {
                if (!old->protectedReason.isEmpty()) fail(old->protectedReason);
                if (parseIdentifierList(o.expression,k)==old->columns) continue;
                out<<indexSql(p,after,o)<<dropObject(p,before,*old);
                continue;
            }
            out<<indexSql(p,after,o);
            if((quesail::usesNativePostgres(k) || usesGaussJdbc(k) || usesPostgresTableDesignJdbc(k) || k==K::Firebird || k==K::Db2) && !o.comment.isEmpty())
                out<<"COMMENT ON INDEX "+qualifiedIndex(p,after.node,o.name)+" IS "+ddlLiteral(o.comment,k);
            if(k==K::Firebird && !o.enabled)out<<stateSql(p,after,o);
        }
        else if(o.kind==TableObjectKind::Trigger){if(k==K::DuckDb)fail("DuckDB 无表触发器");if(o.sql.trimmed().isEmpty())fail("请填写完整 CREATE TRIGGER 定义");validateObjectSql(p,after,o);auto ts=tokens(o.sql,k);int i=0;while(i<ts.size() && ts[i].kind==sql::TokenKind::Comment)++i;QString prefix;for(int j=i;j<qMin(int(ts.size()),i+40);++j)prefix+=ts[j].text.toUpper()+" ";if(!prefix.startsWith("CREATE ") || !prefix.contains("TRIGGER "))fail("触发器需要完整的 CREATE TRIGGER 定义");out<<(k==K::OceanBase ? normalizeOceanBaseTriggerDefiner(o.sql) : o.sql);if(k==K::Firebird && !o.enabled)out<<stateSql(p,after,o);if(!o.enabled && (quesail::usesNativePostgres(k) || k==K::SQLServer || usesOracleSql(k) || usesSchemaOnlyJdbc(k)))out<<(quesail::usesNativePostgres(k)?"ALTER TABLE "+table+" DISABLE TRIGGER "+tableDdlIdentifier(o.name,k):k==K::SQLServer?"DISABLE TRIGGER "+qualifiedObject(p,after.node,o.name)+" ON "+table:"ALTER TRIGGER "+qualifiedObject(p,after.node,o.name)+" DISABLE");}
        else if((before.exists || (!o.enabled && k!=K::Dameng && k!=K::Vertica && k!=K::Exasol && k!=K::Teradata) || ((k==K::DatabricksSql || usesSparkObjectDialect(k)) && o.kind==TableObjectKind::Check)) && k!=K::SQLite){if(k==K::DuckDb)fail("DuckDB 请在新建表时定义唯一、外键及检查约束");auto definition=constraintSql(p,after.node,o);if (k==K::Exasol && o.kind==TableObjectKind::ForeignKey) definition+=o.enabled?" ENABLE":" DISABLE";if (k==K::Vertica && o.kind==TableObjectKind::Check) definition+=o.enabled?" ENABLED":" DISABLED";if(quesail::usesNativePostgres(k) && !o.enabled)definition+=" NOT VALID";
            if (k==K::Snowflake && o.kind==TableObjectKind::Check) definition+=" ENABLE NOVALIDATE";
            out<<"ALTER TABLE "+table+(k==K::SQLServer && !o.enabled?" WITH NOCHECK ADD ":" ADD ")+definition;if(k==K::SQLServer && !o.enabled)out<<"ALTER TABLE "+table+" NOCHECK CONSTRAINT "+tableDdlIdentifier(o.name,k);}
    }return out;}
bool supportsIndexTablespace(DatabaseKind kind) {
    return usesPostgresCatalogDdl(kind) || kind == K::YugabyteDb ||
        usesPostgresJdbcBindings(kind) || usesOracleSql(kind) || kind == K::YashanDb || kind == K::Db2;
}
bool supportsTableTablespace(DatabaseKind kind, bool existing) {
    if (kind == K::Db2 || kind == K::YashanDb || kind==K::GBase8a) return !existing;
    return (usesNativePostgres(kind) && kind != K::CockroachDb && kind != K::Doltgres) || usesPostgresJdbcBindings(kind) ||
        usesOracleSql(kind) || kind == K::Dameng || usesStandardMySqlDialect(kind) || kind == K::OceanBase ||
        kind == K::PolarDbMySql || kind == K::PolarDbXStandard || kind == K::GreatSql;
}

namespace {
bool isInnoDb(const QString& engine) {
    return engine.compare("InnoDB", Qt::CaseInsensitive) == 0;
}
} // namespace

QString tableOptionsSql(const ConnectionProfile& p,const TableDefinition& d){QString out;auto ident=[&](const QString& value){if(!QRegularExpression("^[A-Za-z][A-Za-z0-9_]*$").match(value).hasMatch())fail("表选项格式无效："+value);return value;};
    if (p.driver == K::PolarDbXStandard && d.engine.compare("Sequence",Qt::CaseInsensitive)==0)
        fail("请通过序列设计器新建 Sequence Engine 序列。");
    if(mysql(p.driver)){if(!d.engine.isEmpty())out+=" ENGINE="+ident(d.engine);if(!d.charset.isEmpty())out+=" DEFAULT CHARACTER SET="+ident(d.charset);if(!d.collation.isEmpty())out+=" COLLATE="+ident(d.collation);if(!d.rowFormat.isEmpty())out+=" ROW_FORMAT="+ident(d.rowFormat);if(!d.comment.isEmpty())out+=" COMMENT="+ddlLiteral(d.comment,p.driver);}
    if(p.driver==K::SQLite){if(d.withoutRowid)out+=" WITHOUT ROWID";if(d.strict)out+=d.withoutRowid?", STRICT":" STRICT";}
    if (p.driver==K::Snowflake && !d.comment.isEmpty()) out+=" COMMENT="+snowflakeLiteral(d.comment);
    if (p.driver==K::Impala) {
        const auto format=d.engine.isEmpty() ? QString("PARQUET") : d.engine.trimmed().toUpper();
        if (!QStringList{"PARQUET","ORC","TEXTFILE","AVRO","KUDU","ICEBERG"}.contains(format))
            fail("请选择 Impala 支持的表存储格式。");
        if (format=="KUDU") {
            QStringList keys;
            for (const auto& column:d.columns)
                if (column.primaryKey) keys<<tableDdlIdentifier(column.name,p.driver);
            if (keys.isEmpty()) fail("Kudu 托管表需要主键。");
            out+=" PARTITION BY HASH ("+keys.join(", ")+") PARTITIONS 8";
        }
        if (!d.comment.isEmpty()) out+=" COMMENT "+hiveSqlLiteral(d.comment);
        out+=" STORED AS "+format;
        if (format=="ICEBERG" && d.node.tableProperties.value("impalaIcebergV2").toBool())
            out+=" TBLPROPERTIES ('format-version'='2')";
    }
    if (usesSparkObjectDialect(p.driver)) {
        const auto format=d.engine.isEmpty() ? QString("PARQUET") : d.engine.trimmed().toUpper();
        if (!QStringList{"PARQUET","ORC","CSV","JSON","AVRO","DELTA","ICEBERG"}.contains(format))
            fail("请选择 Spark 支持的存储提供程序。");
        out+=" USING "+format;
        if (!d.comment.isEmpty()) out+=" COMMENT "+hiveSqlLiteral(d.comment);
        if (d.node.tableProperties.value("sparkDeltaRowTracking").toBool()) {
            if (format!="DELTA") fail("行跟踪选项适用于 Delta 表。");
            out+=" TBLPROPERTIES ('delta.enableRowTracking'='true')";
        }
    }
    if (p.driver==K::Inceptor) {
        const auto format=d.engine.isEmpty() ? QString("ORC") : d.engine.trimmed().toUpper();
        if (!QStringList{"ORC","TORC","PARQUET","TEXTFILE","CSV"}.contains(format))
            fail("请选择 Inceptor 支持的表存储格式。");
        if (!d.comment.isEmpty()) out+=" COMMENT "+transwarpSqlLiteral(d.comment);
        if (format=="TORC") {
            QStringList buckets;
            for (const auto& field:d.columns) if (field.primaryKey>0) buckets<<tableDdlIdentifier(field.name,p.driver);
            if (buckets.isEmpty()) fail("请选择至少一个 TORC 主键字段作为分桶键。");
            const auto count=d.node.tableProperties.value("inceptorBuckets",4).toInt();
            if (count<1 || count>4096) fail("请输入有效的 TORC 分桶数。");
            out+=" CLUSTERED BY ("+buckets.join(", ")+") INTO "+QString::number(count)+" BUCKETS STORED AS ORC_TRANSACTION";
        } else out+=" STORED AS "+format;
    }
    if (p.driver==K::ArgoDb) {
        const auto format=d.engine.isEmpty() ? QString("HOLODESK") : d.engine.trimmed().toUpper();
        if (!QStringList{"HOLODESK","ORC","PARQUET","TEXTFILE"}.contains(format))
            fail("请选择 ArgoDB 支持的存储格式。");
        if (!d.comment.isEmpty()) out+=" COMMENT "+transwarpSqlLiteral(d.comment);
        QStringList keys;
        QStringList buckets;
        if (format=="HOLODESK") {
            for (const auto& field:d.columns) {
                if (!field.primaryKey) continue;
                if (field.name.contains(',') || field.name.trimmed()!=field.name)
                    fail("Holodesk Rowkey 字段名不能包含逗号或首尾空格。");
                keys<<field.name;
                buckets<<tableDdlIdentifier(field.name,p.driver);
            }
            if (!buckets.isEmpty()) out+=" CLUSTERED BY ("+buckets.join(", ")+")";
        }
        out+=" STORED AS "+format;
        if (!keys.isEmpty()) out+=" TBLPROPERTIES ('holodesk.rowkey'="+transwarpSqlLiteral(keys.join(','))+
            ", 'holodesk.rowkey.strategy'='conflict')";
    }
    if (p.driver==K::Hive) {
        const auto format=d.engine.isEmpty() ? QString("ORC") : d.engine.trimmed().toUpper();
        if (!QStringList{"ORC","PARQUET","TEXTFILE","AVRO"}.contains(format)) fail("请选择 Hive 支持的存储格式。");
        if (!d.comment.isEmpty()) out+=" COMMENT "+hiveSqlLiteral(d.comment);
        out+=" STORED AS "+format;
        if (d.node.tableProperties.value("hiveCreateTransactional").toBool()) {
            if (format!="ORC") fail("完整 ACID 表使用 ORC 存储。");
            out+=" TBLPROPERTIES ('transactional'='true')";
        }
    }
    if (p.driver==K::DatabricksSql) {
        out+=" USING DELTA";
        if (!d.comment.isEmpty()) out+=" COMMENT "+databricksLiteral(d.comment);
        if (d.node.tableProperties.value("databricksCatalogCommits").toBool())
            out+=" TBLPROPERTIES ('delta.feature.catalogManaged'='supported')";
    }
    if (!d.tablespace.isEmpty() && supportsTableTablespace(p.driver)) {
        const auto space = storageIdentifier(d.tablespace, p.driver);
        if (mysql(p.driver) && p.driver != K::OceanBase) {
            if (!d.engine.isEmpty() && !isInnoDb(d.engine)) fail("此表空间设置需要 InnoDB 引擎");
            if (d.engine.isEmpty()) out += " ENGINE=InnoDB";
            out += " TABLESPACE=" + space;
        } else if (p.driver == K::Db2) {
            out += " IN " + space;
        } else if (p.driver == K::Dameng) {
            out += " STORAGE(ON " + space + ")";
        } else {
            out += " TABLESPACE " + space;
        }
    }
    return out;
}
QStringList tablePropertySql(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after){QStringList out;auto k=p.driver;auto table=tableDdlName(p,after.node);
    if (k==K::Doltgres || k==K::Derby) {
        if (before.comment!=after.comment || std::any_of(after.columns.cbegin(),after.columns.cend(),[&](const auto& column) {
                const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& field) {
                    return field.name==column.originalName;
                });
                return column.comment!=(old==before.columns.cend() ? QString{} : old->comment);
            }))
            fail(k==K::Derby?"Derby 没有表或字段注释 DDL。":"DoltgreSQL 不保存表或字段注释。");
        if (!after.tablespace.isEmpty()) fail(k==K::Derby?"Derby 表不支持指定表空间。":"DoltgreSQL 不支持指定表空间。");
        return out;
    }
    if(mysql(k) && before.exists && std::tie(before.engine,before.charset,before.collation,before.rowFormat,before.comment)!=std::tie(after.engine,after.charset,after.collation,after.rowFormat,after.comment)){
        auto optionsDefinition = after;
        optionsDefinition.tablespace.clear();
        auto options = tableOptionsSql(p, optionsDefinition);
        if (after.comment.isEmpty() && before.comment != after.comment) options += " COMMENT=''";
        if (!options.isEmpty()) out << "ALTER TABLE " + table + options;
    }
    if (k==K::Impala && before.exists && before.comment!=after.comment)
        out<<"ALTER TABLE "+table+" SET TBLPROPERTIES ('comment'="+hiveSqlLiteral(after.comment)+")";
    if (usesSparkObjectDialect(k) && before.exists && before.comment!=after.comment)
        out<<"COMMENT ON TABLE "+table+" IS "+hiveSqlLiteral(after.comment);
    if (usesHiveFieldDdl(k) && before.exists && before.comment!=after.comment)
        out<<"ALTER TABLE "+table+" SET TBLPROPERTIES ('comment'="+hiveSqlLiteral(after.comment)+")";
    if (k==K::DatabricksSql && before.exists && before.comment!=after.comment)
        out<<"COMMENT ON TABLE "+table+" IS "+databricksLiteral(after.comment);
    if (k==K::Snowflake && before.exists && before.comment!=after.comment) out<<"COMMENT ON TABLE "+table+" IS "+snowflakeLiteral(after.comment);
    if((quesail::usesNativePostgres(k) || usesOracleSql(k) || usesSchemaOnlyJdbc(k) || k==K::DuckDb || k==K::Firebird || k==K::SapHana || hasJdbcTableObjects(k)) && before.comment!=after.comment)out<<"COMMENT ON TABLE "+table+" IS "+lit(after.comment,k);
    if (before.exists && before.tablespace != after.tablespace) {
        if (k==K::TimescaleDb && before.node.tableProperties.value("timescaleAttachedSpaces").toStringList().size()>1)
            fail("该超表关联多个表空间，请先调整附加表空间或按分块迁移。");
        if (!supportsTableTablespace(k, true)) fail("此数据库的表设计器不支持迁移已有表的表空间");
        const auto space = storageIdentifier(after.tablespace, k);
        if (mysql(k) && k != K::OceanBase) {
            if (before.node.tableProperties.value("partitionedTable").toBool())
                fail("分区表需要按分区管理表空间，请使用 SQL");
            if (!isInnoDb(before.engine) || !isInnoDb(after.engine))
                fail("只有 InnoDB 表可以使用此表空间迁移操作");
            out << "ALTER TABLE " + table + " TABLESPACE=" + space;
        } else {
            if (k == K::OceanBase && before.node.tableProperties.value("partitionedTable").toBool())
                fail("OceanBase 分区表的表空间需按分区调整。");
            out << "ALTER TABLE " + table +
                (k == K::Oracle || k == K::Dameng ? " MOVE TABLESPACE " :
                 isOceanBase(k) ? " TABLESPACE " : " SET TABLESPACE ") + space;
        }
    }
    for(const auto& c:after.columns){auto old=std::find_if(before.columns.begin(),before.columns.end(),[&](const auto& a){return a.name==c.originalName;});auto comment=old==before.columns.end()?QString{}:old->comment;if(comment==c.comment)continue;if(quesail::usesNativePostgres(k) || usesOracleSql(k) || usesSchemaOnlyJdbc(k) || k==K::DuckDb || k==K::Firebird || k==K::SapHana || hasJdbcTableObjects(k))out<<"COMMENT ON COLUMN "+table+"."+tableDdlIdentifier(c.name,k)+" IS "+lit(c.comment,k);}
    if(k==K::SQLServer){auto property=[&](QString old,QString value,QString column){if(old==value)return;auto prefix="EXEC sys."+QString(old.isEmpty()?"sp_addextendedproperty":"sp_updateextendedproperty")+" @name=N'MS_Description', @value="+lit(value,k)+", @level0type=N'SCHEMA', @level0name="+lit(after.node.schema,k)+", @level1type=N'TABLE', @level1name="+lit(after.node.object,k);if(!column.isEmpty())prefix+=", @level2type=N'COLUMN', @level2name="+lit(column,k);out<<prefix;};property(before.comment,after.comment,{});for(const auto& c:after.columns){auto old=std::find_if(before.columns.begin(),before.columns.end(),[&](const auto& a){return a.name==c.originalName;});property(old==before.columns.end()?QString{}:old->comment,c.comment,c.name);}}
    return out;
}
QJsonObject tableDefinitionJson(const TableDefinition& d){QJsonArray cols,objects;for(const auto& c:d.columns)cols.append(QJsonObject{{"originalName",c.originalName},{"name",c.name},{"type",c.type},{"default",c.defaultExpression},{"attributes",c.attributes},{"protected",c.protectedReason},{"nullable",c.nullable},{"primaryKey",c.primaryKey},{"comment",c.comment},{"generated",c.generatedExpression},{"generation",c.generation},{"collation",c.collation},{"defaultConstraint",c.defaultConstraint},{"autoIncrement",c.autoIncrement}});for(const auto& o:d.objects)objects.append(QJsonObject{{"kind",int(o.kind)},{"originalName",o.originalName},{"name",o.name},{"expression",o.expression},{"method",o.method},{"predicate",o.predicate},{"comment",o.comment},{"columns",QJsonArray::fromStringList(o.columns)},{"referenceColumns",QJsonArray::fromStringList(o.referenceColumns)},{"referenceDatabase",o.referenceDatabase},{"referenceSchema",o.referenceSchema},{"referenceTable",o.referenceTable},{"onDelete",o.onDelete},{"onUpdate",o.onUpdate},{"sql",o.sql},{"sqlMode",o.sqlMode},{"protected",o.protectedReason},{"unique",o.unique},{"constraint",o.constraint},{"deferrable",o.deferrable},{"initiallyDeferred",o.initiallyDeferred},{"enabled",o.enabled},{"tablespace",o.tablespace},{"tablespaceMovable",o.tablespaceMovable}});return {{"columns",cols},{"objects",objects},{"comment",d.comment},{"primaryKeyName",d.primaryKeyName},{"engine",d.engine},{"charset",d.charset},{"collation",d.collation},{"rowFormat",d.rowFormat},{"tablespace",d.tablespace},{"rawSql",d.rawSql},{"sqlMode",d.sqlMode},{"timescaleTimeColumn",d.timescaleTimeColumn},{"timescaleChunkInterval",d.timescaleChunkInterval},{"cloudberryDistribution",d.cloudberryDistribution},{"goldenDbPlacement",d.goldenDbPlacement},{"goldenDbShardKeys",QJsonArray::fromStringList(d.goldenDbShardKeys)},{"goldenDbGroups",QJsonArray::fromStringList(d.goldenDbGroups)},{"tdSqlLayout",d.tdSqlLayout},{"tdSqlShardKey",d.tdSqlShardKey},{"withoutRowid",d.withoutRowid},{"strict",d.strict},{"detailsLoaded",d.detailsLoaded}};}
TableDefinition tableDefinitionFromJson(const QJsonObject& value){TableDefinition d;for(auto v:value["columns"].toArray()){auto a=v.toObject();TableColumn c;c.originalName=a["originalName"].toString();c.name=a["name"].toString();c.type=a["type"].toString();c.defaultExpression=a["default"].toString();c.attributes=a["attributes"].toString();c.protectedReason=a["protected"].toString();c.nullable=a["nullable"].toBool(true);c.primaryKey=a["primaryKey"].toInt();c.comment=a["comment"].toString();c.generatedExpression=a["generated"].toString();c.generation=a["generation"].toString();c.collation=a["collation"].toString();c.defaultConstraint=a["defaultConstraint"].toString();c.autoIncrement=a["autoIncrement"].toBool();d.columns<<c;}for(auto v:value["objects"].toArray()){auto a=v.toObject();TableObject o;o.kind=TableObjectKind(a["kind"].toInt());o.originalName=a["originalName"].toString();o.name=a["name"].toString();o.expression=a["expression"].toString();o.method=a["method"].toString();o.predicate=a["predicate"].toString();o.comment=a["comment"].toString();for(auto c:a["columns"].toArray())o.columns<<c.toString();for(auto c:a["referenceColumns"].toArray())o.referenceColumns<<c.toString();o.referenceDatabase=a["referenceDatabase"].toString();o.referenceSchema=a["referenceSchema"].toString();o.referenceTable=a["referenceTable"].toString();o.onDelete=a["onDelete"].toString("NO ACTION");o.onUpdate=a["onUpdate"].toString("NO ACTION");o.sql=a["sql"].toString();o.sqlMode=a["sqlMode"].toString();o.protectedReason=a["protected"].toString();o.unique=a["unique"].toBool();o.constraint=a["constraint"].toBool();o.deferrable=a["deferrable"].toBool();o.initiallyDeferred=a["initiallyDeferred"].toBool();o.enabled=a["enabled"].toBool(true);o.tablespace=a["tablespace"].toString();o.tablespaceMovable=a["tablespaceMovable"].toBool(true);d.objects<<o;}d.comment=value["comment"].toString();d.primaryKeyName=value["primaryKeyName"].toString();d.engine=value["engine"].toString();d.charset=value["charset"].toString();d.collation=value["collation"].toString();d.rowFormat=value["rowFormat"].toString();d.tablespace=value["tablespace"].toString();d.rawSql=value["rawSql"].toString();d.sqlMode=value["sqlMode"].toString();d.timescaleTimeColumn=value["timescaleTimeColumn"].toString();d.timescaleChunkInterval=value["timescaleChunkInterval"].toString();d.cloudberryDistribution=value["cloudberryDistribution"].toString();d.goldenDbPlacement=value["goldenDbPlacement"].toString();for(auto v:value["goldenDbShardKeys"].toArray())d.goldenDbShardKeys<<v.toString();for(auto v:value["goldenDbGroups"].toArray())d.goldenDbGroups<<v.toString();d.tdSqlLayout=value["tdSqlLayout"].toString();d.tdSqlShardKey=value["tdSqlShardKey"].toString();d.withoutRowid=value["withoutRowid"].toBool();d.strict=value["strict"].toBool();d.detailsLoaded=value["detailsLoaded"].toBool();return d;}
}
