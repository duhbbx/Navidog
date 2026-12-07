#include "ignite2_objects.hpp"
#include "jdbc_catalog.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/result_export.hpp"
#include "navidog/sql/compiler/compiler.hpp"
#include "navidog/table_actions.hpp"
#include "table_design_internal.hpp"
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QSet>
#include <QSaveFile>
#include <algorithm>
#include <QUuid>

namespace navidog {
namespace {
using design::fail;
constexpr auto kind=DatabaseKind::Ignite2;

QueryResult metadata(Database& db, const QString& sql, const QVector<QVariant>& args, const Cancellation& cancel) {
    auto result=db.executeBound(sql,args,{10000,16*1024*1024,1048576},cancel);
    if (result.cancelled || cancel->load()) fail("Ignite 2 目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Ignite 2 目录返回不完整。");
    return result;
}

QString identifier(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString tableName(const CatalogNode& node) {
    return identifier(node.schema)+"."+identifier(node.object);
}

QVector<QVariant> cacheRecord(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(kind,node)) return {};
    const auto rows=metadata(db,"SELECT t.CACHE_ID,t.CACHE_NAME,t.KEY_TYPE_NAME,t.VALUE_TYPE_NAME,"
        "t.AFFINITY_KEY_COLUMN,c.ATOMICITY_MODE,c.DATA_REGION_NAME,c.CACHE_MODE,c.BACKUPS,t.IS_INDEX_REBUILD_IN_PROGRESS,"
        "c.CACHE_GROUP_NAME,c.WRITE_SYNCHRONIZATION_MODE,c.IS_ENCRYPTION_ENABLED,c.QUERY_PARALLELISM,"
        "c.CACHE_STORE_FACTORY,c.EXPIRY_POLICY_FACTORY,c.IS_READ_THROUGH,c.IS_WRITE_THROUGH,t.KEY_ALIAS,t.VALUE_ALIAS "
        "FROM SYS.TABLES t JOIN SYS.CACHES c ON c.CACHE_ID=t.CACHE_ID AND c.CACHE_NAME=t.CACHE_NAME "
        "WHERE t.SCHEMA_NAME=? AND t.TABLE_NAME=? AND c.CACHE_TYPE='USER'",{node.schema,node.object},cancel);
    return rows.rows.size()==1 && rows.rows.front().size()>=20 ? rows.rows.front() : QVector<QVariant>{};
}

QString cacheIdentity(const CatalogNode& node, const QVector<QVariant>& record) {
    if (record.size()<10 || record[1].toString().isEmpty() ||
        record[2].toString().isEmpty() || record[3].toString().isEmpty()) return {};
    QByteArray encoded;
    QDataStream stream(&encoded,QIODevice::WriteOnly);
    // Ignite 2 includes cache names and type identities, but repeats cache IDs for reused names.
    stream<<node.schema<<node.object<<record.mid(0,6);
    return QString::fromLatin1(QCryptographicHash::hash(encoded,QCryptographicHash::Sha256).toHex());
}

QStringList keyNames(const TableDefinition& table) {
    QStringList names;
    for (const auto position:primaryKeyColumns(table)) names<<table.columns[position].name;
    return names;
}

QString columnSql(const TableColumn& field) {
    if (!ignite2ScalarColumn(field) || !field.attributes.isEmpty() || field.autoIncrement ||
        !field.generatedExpression.isEmpty() || !field.comment.isEmpty() || !field.collation.isEmpty())
        fail("Ignite 2 字段可设置标量类型、常量默认值、空值和主键。");
    design::expression(field.defaultExpression,kind);
    return identifier(field.name)+" "+field.type.simplified().toUpper()+
        (field.nullable && !field.primaryKey ? "" : " NOT NULL")+
        (field.defaultExpression.isEmpty() ? "" : " DEFAULT "+field.defaultExpression);
}

QString nativeDefault(const QVariant& value,const TableColumn& field) {
    if (value.isNull()) return {};
    const auto type=field.type.section('(',0,0).simplified().toUpper();
    if (type.contains("BINARY") || type=="OTHER" || type=="JAVA_OBJECT")
        fail("Ignite 2 目录没有返回可重放的二进制或自定义默认值。");
    if (type=="DATE" || type=="TIME" || type=="TIMESTAMP")
        return type+" "+design::lit(value.toString(),kind);
    if (type.contains("CHAR") || type=="UUID") return design::lit(value.toString(),kind);
    const auto spelling=value.toString();
    static const QRegularExpression literal(R"(\A(?:TRUE|FALSE|[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:E[+-]?[0-9]+)?)\z)",
        QRegularExpression::CaseInsensitiveOption);
    if (!literal.match(spelling).hasMatch()) fail("Ignite 2 目录默认值格式无法安全重放。");
    return spelling;
}

QString indexTerms(const TableObject& value) {
    const auto tokens=design::tokens(value.expression,kind);
    if (tokens.isEmpty() && !value.columns.isEmpty()) return formatIdentifierList(value.columns,kind);
    QStringList fields;
    QSet<QString> used;
    qsizetype i=0;
    while (i<tokens.size()) {
        const auto& token=tokens[i++];
        if (token.kind!=sql::TokenKind::Identifier && token.kind!=sql::TokenKind::Word)
            fail("Ignite 2 索引只支持字段名与 ASC 或 DESC。");
        const auto field=design::unquote(token.text);
        if (used.contains(field)) fail("Ignite 2 索引字段不能重复。");
        used.insert(field);
        auto sql=identifier(field);
        if (i<tokens.size()) {
            const auto order=tokens[i].text.toUpper();
            if (order=="ASC" || order=="DESC") {
                sql+=" "+order;
                ++i;
            }
        }
        fields<<sql;
        if (i<tokens.size() && (tokens[i++].text!="," || i==tokens.size()))
            fail("请用逗号分隔 Ignite 2 索引字段。");
    }
    if (fields.isEmpty()) fail("请选择 Ignite 2 索引字段。");
    return fields.join(", ");
}
}

QString ignite2TableIdentity(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    return cacheIdentity(node,cacheRecord(db,node,cancel));
}

bool ignite2TransactionalTable(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto record=cacheRecord(db,node,cancel);
    if (record.isEmpty() || record[5]!="TRANSACTIONAL" || record[9].toBool() ||
        (!node.key.isEmpty() && cacheIdentity(node,record)!=node.key)) return false;
    const auto capability=db.jdbcMetadata(JdbcMetadata::TransactionSupport,{},{},{1,4096,1024},cancel);
    if (capability.cancelled || cancel->load() || !capability.error.isEmpty() || capability.rows.size()!=1 ||
        !capability.rows.front().value(0).toBool()) return false;
    try {
        const auto engine=db.execute("SELECT QUERY_ENGINE()",{1,4096,1024},cancel);
        return !engine.cancelled && !cancel->load() && engine.error.isEmpty() && engine.rows.size()==1 &&
            engine.rows.front().value(0).toString().compare("calcite",Qt::CaseInsensitive)==0;
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        return false;
    }
}

bool ignite2ScalarColumn(const TableColumn& field) {
    static const QRegularExpression supported(
        R"(\A(?:BOOLEAN|BOOL|TINYINT|SMALLINT|INT(?:EGER)?|BIGINT|REAL|FLOAT|DOUBLE(?: PRECISION)?|UUID|DATE|(?:TIME|TIMESTAMP)(?:\([0-9]\))?|(?:DECIMAL|NUMERIC)(?:\([1-9][0-9]{0,5}(?:,\s*[0-9]{1,5})?\))?|(?:VARCHAR|CHAR|CHARACTER(?: VARYING)?|VARBINARY|BINARY)(?:\([1-9][0-9]{0,9}\))?)\z)");
    return supported.match(field.type.simplified().toUpper()).hasMatch();
}

QString ignite2BoundValue(const QString& marker, QVariant& value, const TableColumn& field) {
    if (!ignite2ScalarColumn(field)) fail("Ignite 2 需要可绑定的标量字段。");
    const auto type=field.type.simplified().toUpper();
    if (type.contains("BINARY") && value.isValid() && !value.isNull() && value.metaType().id()!=QMetaType::QByteArray) {
        static const QRegularExpression hex(R"(\A(?:[A-Fa-f0-9]{2})*\z)");
        if (!hex.match(value.toString()).hasMatch()) fail("Ignite 2 二进制值需要十六进制字节。");
        value=QByteArray::fromHex(value.toString().toLatin1());
    }
    return "CAST("+marker+" AS "+type+")";
}

TableDefinition readIgnite2Table(Database& db, const CatalogNode& node, const Cancellation& cancel, bool details) {
    auto table=readJdbcTable(db,node,cancel,node.kind=="table",true);
    if (node.kind!="table") return table;
    const auto cache=cacheRecord(db,node,cancel);
    const auto id=cacheIdentity(node,cache);
    if (id.isEmpty() || (!node.key.isEmpty() && node.key!=id)) fail("Ignite 2 表与缓存身份发生变化，请重新读取。");
    table.node.key=id;
    table.node.tableProperties["ignite2CacheName"]=cache[1];
    table.node.tableProperties["ignite2Affinity"]=cache[4];
    table.node.tableProperties["ignite2Atomicity"]=cache[5];
    table.node.tableProperties["ignite2DataRegion"]=cache[6];
    table.node.tableProperties["ignite2CacheMode"]=cache[7];
    table.node.tableProperties["ignite2Backups"]=cache[8];
    table.node.tableProperties["ignite2StorageSettings"]=QVariantList(cache.cbegin()+10,cache.cend());
    table.node.tableProperties["ignite2ValueType"]=cache[3];
    table.node.tableProperties["ignite2KeyType"]=cache[2];
    table.detailsLoaded=details;
    if (keyNames(table).isEmpty()) fail("Ignite 2 JDBC 未返回完整主键。");
    const auto values=metadata(db,"SELECT COLUMN_NAME,DEFAULT_VALUE FROM SYS.TABLE_COLUMNS WHERE SCHEMA_NAME=? AND TABLE_NAME=?",
        {node.schema,node.object},cancel);
    QMap<QString,QVariant> defaults;
    for (const auto& row:values.rows) if (row.size()>=2) defaults.insert(row[0].toString(),row[1]);
    for (auto& field:table.columns) {
        if (!defaults.contains(field.name)) {
            field.protectedReason="此字段由 Ignite 2 缓存映射管理。";
            continue;
        }
        try {
            field.defaultExpression=nativeDefault(defaults.value(field.name),field);
        } catch (const std::exception& error) {
            field.protectedReason=QString::fromUtf8(error.what());
        }
    }
    if (!details) return table;
    const auto indexes=metadata(db,"SELECT INDEX_NAME,INDEX_TYPE,COLUMNS,IS_PK,IS_UNIQUE,INLINE_SIZE "
        "FROM SYS.INDEXES WHERE SCHEMA_NAME=? AND TABLE_NAME=? ORDER BY INDEX_NAME",
        {node.schema,node.object},cancel);
    QSet<QString> indexNames;
    for (const auto& row:indexes.rows) indexNames.insert(row.value(0).toString());
    for (const auto& row:indexes.rows) {
        if (row.size()<6 || row[0].toString().isEmpty()) fail("Ignite 2 索引目录返回不完整。");
        if (row[3].toBool()) continue;
        TableObject index;
        index.name=index.originalName=row[0].toString();
        index.method=row[1].toString();
        index.expression=row[2].toString();
        index.unique=row[4].toBool();
        if (index.unique || index.method!="SORTED" || index.name=="AFFINITY_KEY" ||
            (index.name.endsWith("_proxy") && indexNames.contains(index.name.chopped(6))))
            index.protectedReason="系统、代理和非 B 树索引由 Ignite 2 管理。";
        else if (!row[5].isNull() && row[5].toInt()>=0) index.sqlMode=QString::number(row[5].toInt());
        table.objects<<index;
    }
    return table;
}

QString ignite2CreateTable(const TableDefinition& table) {
    QStringList fields;
    QSet<QString> known;
    for (const auto& field:table.columns) {
        if (known.contains(field.name)) fail("Ignite 2 字段名称不能重复。");
        known.insert(field.name);
        fields<<columnSql(field);
    }
    const auto key=keyNames(table);
    if (key.isEmpty()) fail("Ignite 2 表需要主键。");
    fields<<"PRIMARY KEY ("+formatIdentifierList(key,kind)+")";
    auto create="CREATE TABLE "+tableName(table.node)+" (\n    "+fields.join(",\n    ")+"\n)";
    const auto atomicity=table.node.tableProperties.value("ignite2Atomicity").toString();
    if (!atomicity.isEmpty()) {
        if (atomicity!="ATOMIC" && atomicity!="TRANSACTIONAL") fail("请选择 Ignite 2 原生缓存原子模式。");
        create+=" WITH \"ATOMICITY="+atomicity+"\"";
    }
    return create;
}

QString ignite2IndexSql(const CatalogNode& node, const TableObject& index) {
    if (index.kind!=TableObjectKind::Index || index.unique || index.constraint ||
        !index.predicate.isEmpty() || !index.comment.isEmpty() || !index.sql.isEmpty() ||
        (!index.method.isEmpty() && index.method!="SORTED"))
        fail("Ignite 2 对象编辑支持普通字段排序索引。");
    QString options;
    if (!index.sqlMode.isEmpty()) {
        bool valid=false;
        const auto inlineSize=index.sqlMode.toInt(&valid);
        if (!valid || inlineSize<0) fail("Ignite 2 索引 INLINE_SIZE 无效。");
        options=" INLINE_SIZE "+QString::number(inlineSize);
    }
    return "CREATE INDEX "+identifier(index.name)+" ON "+tableName(node)+" ("+indexTerms(index)+")"+options;
}

QStringList ignite2TableScript(const TableDefinition& table,const CatalogNode& destination) {
    if (!table.exists || !table.detailsLoaded || table.columns.isEmpty() || table.node.schema!=destination.schema)
        fail("请先读取同一 Ignite 2 Schema 中的完整表定义。");
    const auto& props=table.node.tableProperties;
    const auto cache=props.value("ignite2CacheName").toString();
    const auto base="SQL_"+table.node.schema+"_"+table.node.object;
    const auto valueType=props.value("ignite2ValueType").toString();
    const auto keyType=props.value("ignite2KeyType").toString();
    const auto key=keyNames(table);
    const auto settings=props.value("ignite2StorageSettings").toList();
    static const QRegularExpression generatedType(
        R"(\A[0-9A-Fa-f]{8}_[0-9A-Fa-f]{4}_[0-9A-Fa-f]{4}_[0-9A-Fa-f]{4}_[0-9A-Fa-f]{12}\z)");
    if (settings.size()!=10 || cache!=base || !valueType.startsWith(base+"_") ||
        !generatedType.match(valueType.mid(base.size()+1)).hasMatch() ||
        (key.size()>1 ? keyType!=valueType+"_KEY" : !keyType.startsWith("java.")) ||
        !settings[4].isNull() || !settings[5].isNull() || settings[6].toBool() || settings[7].toBool() ||
        !settings[9].toString().isEmpty())
        fail("Ignite 2 的自定义缓存映射、缓存存储或过期策略需要从集群配置迁移。");
    if (std::any_of(table.columns.cbegin(),table.columns.cend(),[](const auto& field) {
        return !field.protectedReason.isEmpty();
    })) fail("Ignite 2 表包含目录未完整返回的字段，未生成脚本。");

    const auto optionValue=[](const QString& value) {
        if (value.trimmed()!=value || value.contains(',') || value.contains('=') ||
            value.contains('"') || value.contains('\r') || value.contains('\n') || value.contains(QChar::Null))
            fail("Ignite 2 缓存设置包含 SQL WITH 子句不能安全重放的值。");
        return value;
    };
    const auto mode=props.value("ignite2CacheMode").toString();
    const auto sync=settings[1].toString();
    const auto atomicity=props.value("ignite2Atomicity").toString();
    if ((mode!="PARTITIONED" && mode!="REPLICATED") || (atomicity!="ATOMIC" && atomicity!="TRANSACTIONAL") ||
        (sync!="FULL_SYNC" && sync!="FULL_ASYNC" && sync!="PRIMARY_SYNC") || settings[3].toInt()!=1)
        fail("Ignite 2 当前缓存模式或查询并行设置需要在集群配置中迁移。");
    QStringList options{"TEMPLATE="+mode,"ATOMICITY="+atomicity,"WRITE_SYNCHRONIZATION_MODE="+sync,
        QString("ENCRYPTED=")+(settings[2].toBool()?"true":"false")};
    if (mode=="PARTITIONED") {
        bool valid=false;
        const auto backups=props.value("ignite2Backups").toInt(&valid);
        if (!valid || backups<0) fail("Ignite 2 副本数无法确认。");
        options<<"BACKUPS="+QString::number(backups);
    }
    const auto group=settings[0].toString();
    if (!group.isEmpty() && group!=cache) options<<"CACHE_GROUP="+optionValue(group);
    const auto region=props.value("ignite2DataRegion").toString();
    if (!region.isEmpty()) options<<"DATA_REGION="+optionValue(region);
    const auto affinity=props.value("ignite2Affinity").toString();
    if (!affinity.isEmpty() && !(key.size()==1 && key.front()==affinity)) {
        const auto matchCount=std::count_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& field) {
            return field.name.compare(affinity,Qt::CaseInsensitive)==0;
        });
        if (!key.contains(affinity) || matchCount!=1) fail("Ignite 2 无法精确重放此共置字段。");
        options<<"AFFINITY_KEY="+optionValue(affinity);
    }
    auto copy=table;
    copy.node=destination;
    copy.node.tableProperties.remove("ignite2Atomicity");
    QStringList commands{ignite2CreateTable(copy)+" WITH \""+options.join(",")+"\""};
    for (auto index:table.objects) {
        if (index.name=="AFFINITY_KEY" || index.unique ||
            (index.name.endsWith("_proxy") && !index.protectedReason.isEmpty())) continue;
        if (!index.protectedReason.isEmpty()) fail("Ignite 2 表存在无法重放的索引。");
        const auto terms=design::tokens(index.expression,kind);
        qsizetype end=index.expression.size();
        for (qsizetype position=0; position<terms.size(); ++position) {
            const auto& token=terms[position];
            // The H2 engine appends its internal key column to ordinary sorted indexes.
            if (design::unquote(token.text)=="_KEY") {
                if (position==0 || terms[position-1].text!="," ||
                    position+2!=terms.size() || terms.back().text!="ASC")
                    fail("Ignite 2 索引包含无法重放的缓存键。");
                end=terms[position-1].begin;
                break;
            }
        }
        index.expression=index.expression.left(end);
        if (destination.object!=table.node.object)
            index.name="NDG_"+QUuid::createUuid().toString(QUuid::Id128).toUpper();
        commands<<ignite2IndexSql(destination,index);
    }
    return commands;
}

namespace {
void verifyTableSnapshot(Database& db,const TableDefinition& original,const Cancellation& cancel) {
    const auto current=readIgnite2Table(db,original.node,cancel,true);
    if (current.node.key!=original.node.key || current.node.tableProperties!=original.node.tableProperties ||
        current.columns!=original.columns || current.objects!=original.objects)
        fail("Ignite 2 表在操作期间发生变化，请重新读取。");
}

QStringList fieldNames(const TableDefinition& table) {
    QStringList names;
    for (const auto& field:table.columns) names<<field.name;
    return names;
}

void writeSql(QIODevice& file,QString command,const Cancellation& cancel) {
    if (cancel->load()) fail("导出已停止。");
    command=command.trimmed();
    if (!command.endsWith(';')) command+=';';
    const auto bytes=(command+"\n\n").toUtf8();
    if (file.write(bytes)!=bytes.size()) fail(file.errorString());
}
}

QStringList readIgnite2SchemaScript(Database& db,const CatalogNode& scope,const TaskContext& context) {
    const auto& cancel=context.cancel;
    if (scope.kind!="schema" || scope.schema.isEmpty() || isSystemCatalogNode(kind,scope))
        fail("请选择 Ignite 2 用户 Schema。");
    const auto inventory=[&](const QString& sql) { return metadata(db,sql,{scope.schema},cancel).rows; };
    const QString schemasSql="SELECT PREDEFINED FROM SYS.SCHEMAS WHERE SCHEMA_NAME=?";
    const QString tablesSql="SELECT TABLE_NAME FROM SYS.TABLES WHERE SCHEMA_NAME=? ORDER BY TABLE_NAME";
    const QString viewsSql="SELECT \"NAME\",\"SQL\" FROM SYS.VIEWS WHERE \"SCHEMA\"=? ORDER BY \"NAME\"";
    const auto schema=inventory(schemasSql);
    if (schema.size()!=1 || schema.front().isEmpty()) fail("Ignite 2 Schema 目录发生变化。");
    const auto tables=inventory(tablesSql);
    const auto views=inventory(viewsSql);
    QVector<TableDefinition> definitions;
    QStringList script;
    for (const auto& row:tables) {
        auto node=scope;
        node.kind="table";
        node.object=node.name=row.value(0).toString();
        node.key.clear();
        const auto definition=readIgnite2Table(db,node,cancel,true);
        script<<ignite2TableScript(definition,definition.node);
        definitions<<definition;
        if (context.report) context.report({definitions.size(),tables.size()+views.size(),TaskUnit::Items,
            "正在读取 Ignite 2 Schema 结构"});
    }

    namespace compiler=sql::compiler;
    struct View { QString query; QSet<QString> dependencies; };
    QMap<QString,View> remaining;
    for (const auto& row:views) {
        const auto name=row.value(0).toString();
        const auto query=row.value(1).toString().trimmed();
        if (name.isEmpty() || query.isEmpty() || remaining.contains(name))
            fail("Ignite 2 视图目录返回不完整。");
        remaining.insert(name,{query,{}});
    }
    for (auto view=remaining.begin(); view!=remaining.end(); ++view) {
        compiler::LanguageOptions options;
        options.shouldStop=[&]{return cancel->load();};
        const auto parsed=compiler::compile(compiler::Dialect::Ignite2,view->query.toStdString(),options);
        if (cancel->load()) fail("导出已停止。");
        if (!parsed->syntaxValid || parsed->model.roots.size()!=1)
            fail("无法确定 Ignite 2 视图的完整依赖顺序："+view.key());
        for (const auto& query:parsed->model) for (const auto& relation:query.tables) {
            if (relation.query || relation.pseudo || relation.name.empty() || relation.name.size()>2) continue;
            if (relation.name.size()==2 && QString::fromStdString(relation.name.front())!=scope.schema) continue;
            const auto name=QString::fromStdString(relation.name.back());
            if (remaining.contains(name)) view->dependencies.insert(name);
        }
    }
    qint64 done=tables.size();
    while (!remaining.isEmpty()) {
        const auto ready=std::find_if(remaining.cbegin(),remaining.cend(),[](const auto& view) {
            return view.dependencies.isEmpty();
        });
        if (ready==remaining.cend()) fail("Ignite 2 视图存在无法排序的依赖。");
        const auto name=ready.key();
        script<<"CREATE VIEW "+identifier(scope.schema)+"."+identifier(name)+" AS\n"+ready->query;
        remaining.remove(name);
        for (auto& view:remaining) view.dependencies.remove(name);
        if (context.report) context.report({++done,tables.size()+views.size(),TaskUnit::Items,
            "正在读取 Ignite 2 Schema 结构"});
    }
    for (const auto& definition:definitions) verifyTableSnapshot(db,definition,cancel);
    if (inventory(schemasSql)!=schema || inventory(tablesSql)!=tables || inventory(viewsSql)!=views)
        fail("Ignite 2 Schema 在导出期间发生变化。");
    return script;
}

QString exportIgnite2Schema(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                            const TaskContext& context) {
    try {
        if (profile.driver!=kind || profile.http.enabled || path.isEmpty())
            fail("请选择 Ignite 2 用户 Schema 和输出文件。");
        auto target=profile;
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        const auto script=readIgnite2SchemaScript(*db,node,context);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const QByteArray header="-- Apache Ignite 2. Configure and select the source Schema before replay.\n"
            "-- Create any referenced cache groups, data regions, external tables and functions first.\n\n";
        if (file.write(header)!=header.size()) fail(file.errorString());
        for (const auto& statement:script) writeSql(file,statement,context.cancel);
        if (context.cancel->load()) fail("导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

TableTaskResult exportIgnite2Table(Database& db,const TableTask& task,const TaskContext& context) {
    TableTaskResult result;
    const auto& cancel=context.cancel;
    const auto table=readIgnite2Table(db,task.node,cancel,true);
    const auto script=ignite2TableScript(table,table.node);
    if (task.path.isEmpty()) fail("请选择输出文件。");
    QSaveFile file(task.path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    for (const auto& statement:script) writeSql(file,statement,cancel);
    if (task.withData) {
        const auto names=fieldNames(table);
        const auto columns=formatIdentifierList(names,kind);
        const auto keys=formatIdentifierList(keyNames(table),kind);
        const auto limits=QueryLimits{100000,48*1024*1024,1024*1024,true};
        auto data=db.execute("SELECT "+columns+" FROM "+tableName(table.node)+" ORDER BY "+keys,limits,cancel);
        if (data.cancelled || cancel->load()) fail("导出已停止。");
        if (!data.error.isEmpty()) fail(data.error);
        if (data.truncated || data.cellTruncated || data.columns!=names)
            fail("Ignite 2 数据读取超过上限或字段已变化，文件未保存。");
        data.columnTypes.clear();
        for (const auto& field:table.columns) data.columnTypes<<field.type;
        const auto sql=exportInsertRows(data,kind,table.node.schema,table.node.object,cancel);
        if (file.write(sql)!=sql.size()) fail(file.errorString());
        result.rows=data.rows.size();
        if (context.report) context.report({result.rows,result.rows,TaskUnit::Rows,"已读取表数据"});
    }
    verifyTableSnapshot(db,table,cancel);
    if (cancel->load()) fail("导出已停止。");
    if (!file.commit()) fail(file.errorString());
    result.applied=true;
    result.report=task.withData ? QString("已导出 Ignite 2 表结构与 %1 行数据。").arg(result.rows) : "已导出 Ignite 2 表结构。";
    return result;
}

TableTaskResult copyIgnite2Table(Database& db,const TableTask& task,const TaskContext& context) {
    TableTaskResult result;
    const auto& cancel=context.cancel;
    auto target=task.node;
    target.name=target.object=task.targetName;
    target.key.clear();
    bool created=false;
    bool submittingDdl=false;
    bool transaction=false;
    bool committing=false;
    try {
        const auto source=readIgnite2Table(db,task.node,cancel,true);
        const bool withData=task.action==TableAction::CopyData;
        const auto commands=ignite2TableScript(source,target);
        const auto targetCache="SQL_"+target.schema+"_"+target.object;
        if (!metadata(db,"SELECT CACHE_NAME FROM SYS.CACHES WHERE CACHE_NAME=?",{targetCache},cancel).rows.isEmpty())
            fail("Ignite 2 目标缓存名称已存在。");
        if (withData && !ignite2TransactionalTable(db,source.node,cancel))
            fail("复制数据需要 Calcite 与支持 SQL 事务的 TRANSACTIONAL 源表。");
        verifyTableSnapshot(db,source,cancel);
        for (int i=0; i<commands.size(); ++i) {
            if (cancel->load()) fail("复制已停止。");
            submittingDdl=true;
            const auto write=db.execute(commands[i],{1,8192,4096},cancel);
            submittingDdl=write.executionUnknown || write.cancelled;
            if (!write.error.isEmpty()) fail(write.error);
            if (write.cancelled) fail("复制已停止。");
            if (i==0) created=true;
            if (context.report) context.report({i+1,commands.size(),TaskUnit::Items,"正在复制 Ignite 2 表结构"});
        }
        const auto destination=readIgnite2Table(db,target,cancel,true);
        auto expectedStorage=source.node.tableProperties.value("ignite2StorageSettings").toList();
        if (expectedStorage[0]==source.node.tableProperties.value("ignite2CacheName"))
            expectedStorage[0]=targetCache;
        const auto requestedIndexCount=commands.size()-1;
        if (destination.node.tableProperties.value("ignite2CacheName").toString()!=targetCache ||
            destination.node.tableProperties.value("ignite2StorageSettings").toList()!=expectedStorage ||
            destination.node.tableProperties.value("ignite2Atomicity")!=source.node.tableProperties.value("ignite2Atomicity") ||
            destination.node.tableProperties.value("ignite2CacheMode")!=source.node.tableProperties.value("ignite2CacheMode") ||
            destination.node.tableProperties.value("ignite2DataRegion")!=source.node.tableProperties.value("ignite2DataRegion") ||
            destination.node.tableProperties.value("ignite2Affinity")!=source.node.tableProperties.value("ignite2Affinity") ||
            destination.node.tableProperties.value("ignite2Backups")!=source.node.tableProperties.value("ignite2Backups") ||
            destination.columns!=source.columns || destination.node.key.isEmpty() ||
            destination.node.key==source.node.key ||
            std::count_if(destination.objects.cbegin(),destination.objects.cend(),[](const auto& index) {
                return index.protectedReason.isEmpty();
            })!=requestedIndexCount)
            fail("复制后的 Ignite 2 字段或索引与已提交的定义不符，请核对目标表。");
        verifyTableSnapshot(db,source,cancel);
        if (withData) {
            if (!ignite2TransactionalTable(db,destination.node,cancel))
                fail("Ignite 2 目标表需要支持 SQL 事务。");
            const auto begin=db.transaction(TransactionAction::Begin,cancel);
            if (begin.cancelled || cancel->load()) fail("复制已停止。");
            if (!begin.error.isEmpty()) fail(begin.error);
            transaction=true;
            if (ignite2TableIdentity(db,source.node,cancel)!=source.node.key ||
                ignite2TableIdentity(db,destination.node,cancel)!=destination.node.key)
                fail("Ignite 2 事务中的源表或目标表身份已变化。");
            const auto columns=formatIdentifierList(fieldNames(source),kind);
            const auto write=db.execute("INSERT INTO "+tableName(destination.node)+" ("+columns+") SELECT "+
                columns+" FROM "+tableName(source.node),{1,8192,4096},cancel);
            if (write.cancelled || cancel->load()) fail("复制已停止。");
            if (write.executionUnknown || !write.error.isEmpty())
                fail(write.error.isEmpty()?QString("Ignite 2 数据语句执行状态待确认。"):write.error);
            committing=true;
            const auto commit=db.transaction(TransactionAction::Commit,cancel);
            if (commit.cancelled || cancel->load() || commit.executionUnknown) fail("Ignite 2 事务提交状态待确认。");
            if (!commit.error.isEmpty()) fail(commit.error);
            transaction=false;
            committing=false;
            result.rows=write.affectedRows;
        }
        result.applied=true;
        result.report=withData ? QString("已复制表结构及 %1 行数据。").arg(result.rows) : "已复制表结构。";
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.commitUnknown=committing || submittingDdl;
        result.partial=created;
        if (transaction && !committing && db.healthy()) {
            try {
                const auto rollback=db.transaction(TransactionAction::Rollback,cancellation());
                result.rolledBack=rollback.error.isEmpty() && !rollback.cancelled && !rollback.executionUnknown;
            } catch (const std::exception&) {}
        }
        if (created) result.error+="\n已保留新建的目标表，请核对目录与数据。";
    }
    return result;
}

QStringList ignite2TableChanges(const TableDefinition& before,const TableDefinition& after) {
    if (isSystemCatalogNode(kind,after.node)) fail("Ignite 2 系统对象仅供查询。");
    if (!after.comment.isEmpty() || !after.tablespace.isEmpty() || !after.charset.isEmpty() ||
        !after.collation.isEmpty() || !after.rowFormat.isEmpty() || !after.engine.isEmpty())
        fail("请选择 Ignite 2 支持的表选项。");
    if (!before.exists) {
        if (!after.objects.isEmpty()) fail("请先创建 Ignite 2 表，再添加索引。");
        return {ignite2CreateTable(after)};
    }
    if (before.node.object!=after.node.object || before.node.schema!=after.node.schema ||
        keyNames(before)!=keyNames(after))
        fail("Ignite 2 不支持重命名表或修改已有主键。");
    const auto prefix="ALTER TABLE "+tableName(before.node)+" ";
    QStringList additions,drops,changes,kept,requested;
    QSet<QString> names,retained;
    for (const auto& field:after.columns) {
        if (names.contains(field.name)) fail("Ignite 2 字段名称不能重复。");
        names.insert(field.name);
        if (field.originalName.isEmpty()) {
            additions<<columnSql(field);
            continue;
        }
        if (!additions.isEmpty() || field.name!=field.originalName || retained.contains(field.name))
            fail("Ignite 2 新字段只能追加，已有字段不能移动或改名。");
        const auto original=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& item) {
            return item.name==field.originalName;
        });
        if (original==before.columns.cend() || *original!=field)
            fail("Ignite 2 已有字段类型、默认值及空值约束不能原位修改。");
        requested<<field.name;
        retained.insert(field.name);
    }
    for (const auto& field:before.columns) {
        if (retained.contains(field.name)) kept<<field.name;
        else if (!field.protectedReason.isEmpty() || field.primaryKey) fail("不能删除 Ignite 2 键或缓存映射字段。");
        else drops<<identifier(field.name);
    }
    if (kept!=requested) fail("Ignite 2 已有字段的顺序不能修改。");
    if (!additions.isEmpty()) changes<<prefix+"ADD COLUMN ("+additions.join(", ")+")";
    if (!drops.isEmpty()) changes<<prefix+"DROP COLUMN ("+drops.join(", ")+")";
    QStringList replacementSql;
    QSet<QString> indexNames;
    for (const auto& index:after.objects) {
        if (indexNames.contains(index.name)) fail("Ignite 2 索引名称不能重复。");
        indexNames.insert(index.name);
    }
    for (const auto& old:before.objects) {
        const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& item) {
            return item.originalName==old.name;
        });
        if (replacement==after.objects.cend()) {
            if (!old.protectedReason.isEmpty()) fail("不能删除 Ignite 2 系统索引。");
            changes<<"DROP INDEX "+identifier(before.node.schema)+"."+identifier(old.name);
        } else if (*replacement!=old) {
            if (!old.protectedReason.isEmpty()) fail("不能替换 Ignite 2 系统索引。");
            if (!replacementSql.isEmpty()) fail("请选择一个 Ignite 2 索引执行替换。");
            if (std::any_of(before.objects.cbegin(),before.objects.cend(),[&](const auto& index) {
                return index.name==replacement->name;
            })) fail("请为 Ignite 2 替代索引填写新的名称。");
            replacementSql<<ignite2IndexSql(after.node,*replacement)
                <<"DROP INDEX "+identifier(before.node.schema)+"."+identifier(old.name);
        }
    }
    for (const auto& index:after.objects) if (index.originalName.isEmpty()) changes<<ignite2IndexSql(after.node,index);
    if (changes.size()>1 || (!changes.isEmpty() && !replacementSql.isEmpty()))
        fail("Ignite 2 结构变更分别提交，请每次保存一项修改。");
    return replacementSql.isEmpty() ? changes : replacementSql;
}

QString ignite2ViewQuery(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto result=metadata(db,"SELECT \"SQL\" FROM SYS.VIEWS WHERE \"SCHEMA\"=? AND \"NAME\"=?",
        {node.schema,node.object},cancel);
    if (result.rows.size()!=1) fail("Ignite 2 目录中未找到当前视图。");
    return result.rows.front().value(0).toString();
}
}
