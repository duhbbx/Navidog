#include "ignite3_objects.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/result_export.hpp"
#include <QSaveFile>
#include <QUuid>
#include "table_design_internal.hpp"
#include <QSet>
#include <limits>

namespace navidog {
namespace {
using design::fail;
constexpr auto kind=DatabaseKind::Ignite3;

QueryResult metadata(Database& db, const QString& sql, const QVector<QVariant>& args, const Cancellation& cancel) {
    auto result=db.executeBound(sql,args,{10000,16*1024*1024,1048576},cancel);
    if (result.cancelled || cancel->load()) fail("Ignite 3 目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Ignite 3 目录返回不完整。");
    return result;
}

QString tableName(const CatalogNode& node) {
    return ignite3Identifier(node.schema)+"."+ignite3Identifier(node.object);
}

QString columnSql(const TableColumn& column) {
    if (!ignite3ScalarColumn(column)) fail("请选择 Ignite 3 支持的标量字段类型。");
    if (column.autoIncrement || !column.generatedExpression.isEmpty() || !column.attributes.isEmpty() ||
        !column.collation.isEmpty() || !column.comment.isEmpty())
        fail("Ignite 3 字段设计支持类型、空值、默认值和主键属性。");
    design::expression(column.defaultExpression,kind);
    return ignite3Identifier(column.name)+" "+column.type.simplified().toUpper()+
        (column.nullable && !column.primaryKey ? "" : " NOT NULL")+
        (column.defaultExpression.isEmpty() ? "" : " DEFAULT "+column.defaultExpression);
}

QString direction(const QString& collation) {
    if (collation=="ASC_NULLS_FIRST") return " ASC NULLS FIRST";
    if (collation=="ASC_NULLS_LAST") return " ASC NULLS LAST";
    if (collation=="DESC_NULLS_FIRST") return " DESC NULLS FIRST";
    if (collation=="DESC_NULLS_LAST") return " DESC NULLS LAST";
    if (collation.isEmpty()) return {};
    fail("Ignite 3 索引返回未知字段排序规则。");
}

QStringList keyNames(const TableDefinition& table) {
    QStringList key;
    for (const auto field:primaryKeyColumns(table)) key<<table.columns[field].name;
    return key;
}

QString indexType(const TableObject& index) {
    const auto type=index.method.trimmed().toUpper();
    if (type.isEmpty()) return "SORTED";
    if (type!="SORTED" && type!="HASH") fail("Ignite 3 索引类型须为 SORTED 或 HASH。");
    return type;
}

QString indexFields(const TableObject& index, const QString& type, const QSet<QString>* allowed=nullptr) {
    const auto source=index.expression.isEmpty() ? formatIdentifierList(index.columns,kind) : index.expression;
    if (source.isEmpty()) fail("请选择至少一个索引字段。");
    const auto tokens=design::tokens(source,kind);
    QStringList emitted;
    QStringList columns;
    qsizetype pos=0;
    while (pos<tokens.size()) {
        if (tokens[pos].kind!=sql::TokenKind::Word && tokens[pos].kind!=sql::TokenKind::Identifier)
            fail("Ignite 3 索引表达式只接受已选字段及原生排序选项。");
        const auto column=design::unquote(tokens[pos++].text);
        if ((allowed && !allowed->contains(column)) || columns.contains(column))
            fail("Ignite 3 索引需要当前表中不重复的字段。");
        columns<<column;
        auto term=ignite3Identifier(column);
        if (type=="SORTED" && pos<tokens.size()) {
            const auto order=tokens[pos].text.toUpper();
            if (order=="ASC" || order=="DESC") {
                term+=" "+order;
                ++pos;
            }
            if (pos+1<tokens.size() && tokens[pos].text.compare("NULLS",Qt::CaseInsensitive)==0) {
                const auto nulls=tokens[pos+1].text.toUpper();
                if (nulls!="FIRST" && nulls!="LAST") fail("NULLS 须使用 FIRST 或 LAST。");
                term+=" NULLS "+nulls;
                pos+=2;
            }
        }
        emitted<<term;
        if (pos<tokens.size() && (tokens[pos++].text!="," || pos==tokens.size()))
            fail("请用逗号分隔 Ignite 3 索引字段。");
    }
    if (columns.isEmpty() || (!index.columns.isEmpty() && columns!=index.columns))
        fail("Ignite 3 索引表达式与字段顺序不一致。");
    return emitted.join(", ");
}

}

QString ignite3Identifier(const QString& value) {
    design::name(value);
    if (value.size()>128) fail("Ignite 3 对象名称最多 128 个字符。");
    return quoteIdentifier(value,kind);
}

QString ignite3TableId(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(kind,node)) return {};
    const auto result=metadata(db,"SELECT TABLE_ID FROM SYSTEM.TABLES WHERE SCHEMA_NAME=? AND TABLE_NAME=?",
        {node.schema,node.object},cancel);
    bool ok=false;
    const auto id=result.rows.value(0).value(0).toInt(&ok);
    if (result.rows.isEmpty()) return {};
    if (result.rows.size()!=1 || !ok || id<=0) fail("无法确认 Ignite 3 表目录身份。");
    return QString::number(id);
}

QString ignite3ColumnType(const QString& nativeType, int precision, int scale, int length) {
    if (nativeType=="STRING" || nativeType=="BYTE_ARRAY") {
        const auto name=nativeType=="STRING" ? QString("VARCHAR") : QString("VARBINARY");
        return length>0 && length<std::numeric_limits<int>::max() ? name+"("+QString::number(length)+")" : name;
    }
    if (nativeType=="DECIMAL") return QString("DECIMAL(%1,%2)").arg(precision).arg(scale);
    if (nativeType=="TIME" || nativeType=="DATETIME" || nativeType=="TIMESTAMP") {
        auto type=nativeType=="TIME" ? QString("TIME") : QString("TIMESTAMP");
        if (precision>=0) type+="("+QString::number(precision)+")";
        if (nativeType=="TIMESTAMP") type+=" WITH LOCAL TIME ZONE";
        return type;
    }
    static const QMap<QString,QString> names{{"INT8","TINYINT"},{"INT16","SMALLINT"},{"INT32","INTEGER"},
        {"INT64","BIGINT"},{"FLOAT","REAL"},{"DOUBLE","DOUBLE"},{"BOOLEAN","BOOLEAN"},{"DATE","DATE"},{"UUID","UUID"}};
    return names.value(nativeType,nativeType);
}

bool ignite3ScalarColumn(const TableColumn& column) {
    static const QRegularExpression supported(
        R"(\A(?:BOOLEAN|TINYINT|SMALLINT|INT(?:EGER)?|BIGINT|REAL|FLOAT|DOUBLE(?: PRECISION)?|UUID|DATE|(?:DECIMAL|NUMERIC)(?:\([1-9][0-9]{0,4}(?:,\s*[0-9]{1,5})?\))?|VARCHAR(?:\([1-9][0-9]{0,9}\))?|VARBINARY(?:\([1-9][0-9]{0,9}\))?|TIME(?:\([0-9]\))?|TIMESTAMP(?:\([0-9]\))?(?: WITH LOCAL TIME ZONE)?)\z)");
    return supported.match(column.type.simplified().toUpper()).hasMatch();
}

bool ignite3SqlTemporalPrecisionSupported(const QString& type) {
    static const QRegularExpression timePrecision(R"(\A(?:TIME|TIMESTAMP)\(([4-9])\))");
    return !timePrecision.match(type.simplified().toUpper()).hasMatch();
}

bool ignite3WritableColumn(const TableColumn& column) {
    return ignite3ScalarColumn(column) && ignite3SqlTemporalPrecisionSupported(column.type);
}

QString ignite3BoundValue(const QString& marker, QVariant& value, const TableColumn& column) {
    if (!ignite3ScalarColumn(column)) fail("Ignite 3 写入需要可无损绑定的标量字段。");
    const auto type=column.type.simplified().toUpper();
    if (type.startsWith("VARBINARY") && value.isValid() && !value.isNull() && value.metaType().id()!=QMetaType::QByteArray) {
        static const QRegularExpression hexadecimal(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
        const auto hex=value.toString();
        if (!hexadecimal.match(hex).hasMatch()) fail("Ignite 3 二进制值请使用完整的十六进制字节。");
        value=QByteArray::fromHex(hex.toLatin1());
    }
    if (type.startsWith("TIME") && value.metaType().id()==QMetaType::QString) {
        auto timestamp=value.toString();
        if (type.startsWith("TIMESTAMP")) {
            if (timestamp.size()>10 && timestamp[10]=='T') timestamp[10]=' ';
            if (timestamp.endsWith('Z')) timestamp.chop(1);
        }
        static const QRegularExpression fraction(R"(\.([0-9]+)\z)");
        const auto nanos=fraction.match(timestamp);
        if (nanos.hasMatch() && nanos.captured(1).size()>3) {
            for (const auto digit:nanos.captured(1).mid(3))
                if (digit!='0') fail("Ignite 3 SQL 写入的时间精度为毫秒。");
            timestamp.chop(nanos.captured(1).size()-3);
        }
        value=timestamp;
    }
    return "CAST("+marker+" AS "+type+")";
}

TableDefinition readIgnite3Table(Database& db, const CatalogNode& node, const Cancellation& cancel, bool details) {
    TableDefinition table;
    table.node=node;
    if (node.kind=="view") {
        const auto result=metadata(db,"SELECT VIEW_ID,VIEW_TYPE FROM SYSTEM.SYSTEM_VIEWS WHERE SCHEMA_NAME=? AND VIEW_NAME=?",
            {node.schema,node.object},cancel);
        const auto id=result.rows.value(0).value(0).toInt();
        if (result.rows.size()!=1 || id<=0 || (!node.key.isEmpty() && node.key!=QString::number(id)))
            fail("无法确认 Ignite 3 系统视图身份。");
        table.node.key=QString::number(id);
        table.node.detail=result.rows.front().value(1).toString();
        // The catalog names the field holding each column's name VIEW_NAME.
        const auto columns=metadata(db,"SELECT VIEW_NAME,COLUMN_TYPE,IS_NULLABLE_COLUMN,COLUMN_PRECISION,COLUMN_SCALE,"
            "COLUMN_LENGTH FROM SYSTEM.SYSTEM_VIEW_COLUMNS WHERE VIEW_ID=?",{id},cancel);
        for (const auto& field:columns.rows) {
            if (field.size()<6 || field[0].toString().isEmpty()) fail("Ignite 3 系统视图字段目录不完整。");
            TableColumn column;
            column.name=column.originalName=field[0].toString();
            column.type=ignite3ColumnType(field[1].toString(),field[3].toInt(),field[4].toInt(),field[5].toInt());
            column.nullable=field[2].toBool();
            table.columns<<column;
        }
        if (table.columns.isEmpty()) fail("Ignite 3 系统视图字段目录不完整。");
        table.exists=true;
        table.detailsLoaded=details;
        return table;
    }
    const auto result=metadata(db,"SELECT TABLE_ID,TABLE_PK_INDEX_ID,ZONE_NAME,STORAGE_PROFILE FROM SYSTEM.TABLES "
        "WHERE SCHEMA_NAME=? AND TABLE_NAME=?",{node.schema,node.object},cancel);
    if (result.rows.size()!=1 || result.rows.front().size()<4) fail("无法确认 Ignite 3 表目录身份。");
    const auto& row=result.rows.front();
    const auto id=row[0].toInt();
    const auto primaryId=row[1].toInt();
    if (id<=0 || primaryId<=0 || (!node.key.isEmpty() && node.key!=QString::number(id)))
        fail("Ignite 3 表身份已经变化，请刷新目录。");
    table.node.kind="table";
    table.node.key=QString::number(id);
    table.node.tableProperties["ignite3Zone"]=row[2].toString();
    table.node.tableProperties["ignite3StorageProfile"]=row[3].toString();
    const auto columns=metadata(db,"SELECT COLUMN_NAME,COLUMN_TYPE,IS_NULLABLE_COLUMN,"
        "COLUMN_PRECISION,COLUMN_SCALE,COLUMN_LENGTH,PK_COLUMN_ORDINAL,COLOCATION_COLUMN_ORDINAL "
        "FROM SYSTEM.TABLE_COLUMNS WHERE TABLE_ID=? ORDER BY COLUMN_ORDINAL",{id},cancel);
    QMap<int,QString> colocate;
    QSet<QString> names;
    for (const auto& field:columns.rows) {
        if (field.size()<8 || field[0].toString().isEmpty() || names.contains(field[0].toString()))
            fail("Ignite 3 字段目录返回不完整。");
        TableColumn column;
        column.name=column.originalName=field[0].toString();
        column.type=ignite3ColumnType(field[1].toString(),field[3].toInt(),field[4].toInt(),field[5].toInt());
        column.nullable=field[2].toBool();
        if (!field[6].isNull()) column.primaryKey=1+field[6].toInt();
        if (!field[7].isNull()) colocate.insert(field[7].toInt(),column.name);
        names.insert(column.name);
        table.columns<<column;
    }
    if (table.columns.isEmpty() || keyNames(table).isEmpty()) fail("Ignite 3 字段或主键目录不完整。");
    table.node.tableProperties["ignite3Colocate"]=QStringList(colocate.values());
    table.exists=true;
    if (!details) return table;

    const auto indexes=metadata(db,"SELECT i.INDEX_ID,i.INDEX_NAME,i.INDEX_TYPE,i.IS_UNIQUE_INDEX,"
        "i.INDEX_STATE,c.COLUMN_NAME,c.COLUMN_COLLATION FROM SYSTEM.INDEXES i "
        "JOIN SYSTEM.INDEX_COLUMNS c ON c.INDEX_ID=i.INDEX_ID WHERE i.TABLE_ID=? ORDER BY i.INDEX_ID,c.COLUMN_ORDINAL",
        {id},cancel);
    QMap<int,TableObject> objects;
    for (const auto& index:indexes.rows) {
        if (index.size()<7 || !names.contains(index[5].toString())) fail("Ignite 3 索引字段目录返回不完整。");
        auto& object=objects[index[0].toInt()];
        object.name=object.originalName=index[1].toString();
        object.method=index[2].toString();
        object.unique=index[3].toBool();
        object.enabled=index[4]=="AVAILABLE";
        if (!object.enabled) object.protectedReason="索引正在构建或删除，请刷新后重试。";
        if (!object.expression.isEmpty()) object.expression+=", ";
        object.columns<<index[5].toString();
        object.expression+=ignite3Identifier(object.columns.back())+direction(index[6].toString());
    }
    if (!objects.contains(primaryId) || objects[primaryId].columns!=keyNames(table))
        fail("Ignite 3 主键索引目录发生变化。");
    const auto primary=objects.take(primaryId);
    table.primaryKeyName=primary.name;
    table.node.tableProperties["ignite3PrimaryMethod"]=primary.method;
    table.node.tableProperties["ignite3PrimaryExpression"]=primary.expression;
    QVariantMap indexIds;
    for (auto index=objects.cbegin();index!=objects.cend();++index) {
        table.objects<<index.value();
        indexIds[index->name]=index.key();
    }
    table.node.tableProperties["ignite3IndexIds"]=indexIds;
    table.detailsLoaded=true;
    return table;
}

QString ignite3IndexSql(const CatalogNode& table, const TableObject& index, const QSet<QString>* allowed) {
    if (index.kind!=TableObjectKind::Index || index.unique || index.constraint || !index.predicate.isEmpty() ||
        !index.tablespace.isEmpty() || !index.comment.isEmpty() || !index.sql.isEmpty())
        fail("Ignite 3 只支持普通 HASH 或 SORTED 辅助索引。");
    const auto type=indexType(index);
    return "CREATE INDEX "+ignite3Identifier(index.name)+" ON "+tableName(table)+" USING "+type+
        " ("+indexFields(index,type,allowed)+")";
}

QString ignite3CreateTable(const TableDefinition& table) {
    QStringList fields;
    QSet<QString> names;
    for (const auto& column:table.columns) {
        if (names.contains(column.name)) fail("Ignite 3 字段名称不能重复。");
        names.insert(column.name);
        fields<<columnSql(column);
    }
    if (fields.isEmpty()) fail("请添加至少一个 Ignite 3 字段。");
    TableObject primary;
    primary.columns=keyNames(table);
    primary.method=table.node.tableProperties.value("ignite3PrimaryMethod",QString("HASH")).toString();
    primary.expression=table.node.tableProperties.value("ignite3PrimaryExpression").toString();
    const auto type=indexType(primary);
    fields<<"PRIMARY KEY USING "+type+" ("+indexFields(primary,type)+")";
    auto statement="CREATE TABLE "+tableName(table.node)+" (\n    "+fields.join(",\n    ")+"\n)";
    auto colocateFields=table.node.tableProperties.value("ignite3Colocate").toStringList();
    const auto colocateInput=table.node.tableProperties.value("ignite3ColocateInput").toString();
    if (!colocateInput.isEmpty()) colocateFields=parseIdentifierList(colocateInput,kind);
    QStringList colocate;
    for (const auto& column:colocateFields) {
        if (!primary.columns.contains(column) || colocate.contains(column))
            fail("Ignite 3 共置键须由不重复的主键字段组成。");
        colocate<<column;
    }
    if (!colocate.isEmpty()) statement+=" COLOCATE BY ("+formatIdentifierList(colocate,kind)+")";
    const auto zone=table.node.tableProperties.value("ignite3Zone").toString();
    const auto storage=table.node.tableProperties.value("ignite3StorageProfile").toString();
    if (!zone.isEmpty()) statement+=" ZONE "+ignite3Identifier(zone);
    if (!storage.isEmpty()) statement+=" STORAGE PROFILE "+design::lit(storage,kind);
    return statement;
}

namespace {
void verifyIgnite3Table(Database& db,const TableDefinition& original,const Cancellation& cancel) {
    const auto current=readIgnite3Table(db,original.node,cancel,true);
    if (current.node.key!=original.node.key || current.node.tableProperties!=original.node.tableProperties ||
        current.columns!=original.columns || current.objects!=original.objects ||
        current.primaryKeyName!=original.primaryKeyName)
        fail("Ignite 3 表结构已变化，请重新读取。");
}

QStringList ignite3FieldNames(const TableDefinition& table) {
    QStringList fields;
    for (const auto& field:table.columns) fields<<field.name;
    return fields;
}

void writeIgnite3Sql(QIODevice& file,const QStringList& script,const Cancellation& cancel) {
    for (const auto& sql:script) {
        if (cancel->load()) fail("导出已停止。");
        const auto bytes=(sql+";\n\n").toUtf8();
        if (file.write(bytes)!=bytes.size()) fail(file.errorString());
    }
}

void checkIgnite3Result(const QueryResult& result,const Cancellation& cancel) {
    if (result.cancelled || cancel->load()) fail("Ignite 3 操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.executionUnknown) fail("Ignite 3 请求结果待确认。");
    if (result.truncated || result.cellTruncated) fail("Ignite 3 结果截断。");
}

bool sameIgnite3Layout(const TableDefinition& first,const TableDefinition& second) {
    if (first.columns!=second.columns || first.objects.size()!=second.objects.size()) return false;
    for (const auto& key:{"ignite3Zone","ignite3StorageProfile","ignite3Colocate",
        "ignite3PrimaryMethod","ignite3PrimaryExpression"}) {
        if (first.node.tableProperties.value(key)!=second.node.tableProperties.value(key)) return false;
    }
    const auto layout=[](const QVector<TableObject>& objects) {
        QStringList definitions;
        for (const auto& item:objects) definitions<<item.method+":"+item.expression;
        definitions.sort();
        return definitions;
    };
    return layout(first.objects)==layout(second.objects);
}
}

QStringList ignite3TableScript(const TableDefinition& original,const CatalogNode& destination) {
    if (!original.exists || !original.detailsLoaded || original.node.kind!="table" || destination.kind!="table" ||
        destination.schema.isEmpty() || destination.object.isEmpty() || isSystemCatalogNode(kind,destination))
        fail("请选择目录中已完整读取的 Ignite 3 用户表。");
    auto table=original;
    table.node.schema=destination.schema;
    table.node.object=destination.object;
    QStringList script{ignite3CreateTable(table)};
    QSet<QString> columns;
    for (const auto& field:table.columns) columns.insert(field.name);
    for (auto index:table.objects) {
        if (!index.enabled || !index.protectedReason.isEmpty())
            fail("有索引正在变更，请等待目录稳定后重试。");
        if (destination.object!=original.node.object || destination.schema!=original.node.schema)
            index.name="NDG_"+QUuid::createUuid().toString(QUuid::Id128).toUpper();
        script<<ignite3IndexSql(table.node,index,&columns);
    }
    return script;
}

QStringList readIgnite3SchemaScript(Database& db,const CatalogNode& scope,const TaskContext& context) {
    const auto& cancel=context.cancel;
    if (scope.kind!="schema" || scope.schema.isEmpty() || isSystemCatalogNode(kind,scope))
        fail("请选择 Ignite 3 用户 Schema。");
    const QString schemasSql="SELECT SCHEMA_ID FROM SYSTEM.SCHEMAS WHERE SCHEMA_NAME=?";
    const QString tablesSql="SELECT TABLE_NAME,TABLE_ID FROM SYSTEM.TABLES WHERE SCHEMA_NAME=? ORDER BY TABLE_NAME";
    const auto inventory=[&](const QString& sql) { return metadata(db,sql,{scope.schema},cancel).rows; };
    const auto schema=inventory(schemasSql);
    if (schema.size()!=1 || schema.front().value(0).isNull()) fail("Ignite 3 Schema 已变化。");
    const auto tables=inventory(tablesSql);
    QVector<TableDefinition> definitions;
    QStringList script{"CREATE SCHEMA IF NOT EXISTS "+ignite3Identifier(scope.schema)};
    for (const auto& entry:tables) {
        auto node=scope;
        node.kind="table";
        node.name=node.object=entry.value(0).toString();
        node.key=entry.value(1).toString();
        if (node.object.isEmpty() || !node.key.toInt()) fail("Ignite 3 Schema 表目录不完整。");
        definitions<<readIgnite3Table(db,node,cancel,true);
        script<<ignite3TableScript(definitions.back(),node);
        if (context.report) context.report({definitions.size(),tables.size(),TaskUnit::Items,"正在读取 Ignite 3 表结构"});
    }
    for (const auto& table:definitions) verifyIgnite3Table(db,table,cancel);
    if (inventory(schemasSql)!=schema || inventory(tablesSql)!=tables)
        fail("Ignite 3 Schema 在读取期间发生变化。");
    return script;
}

QString exportIgnite3Schema(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                            const TaskContext& context) {
    try {
        if (profile.driver!=kind || profile.http.enabled || path.isEmpty())
            fail("请选择 Ignite 3 用户 Schema 和输出文件。");
        auto target=profile;
        // The thin client has no read-only connection option. The export
        // submits only catalog SELECT statements on this isolated session.
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        const auto script=readIgnite3SchemaScript(*db,node,context);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const QByteArray header="-- Apache Ignite 3. Configure the referenced distribution zones and storage profiles before replay.\n"
            "-- The Ignite 3.1 SQL catalog does not report field defaults. Supply defaults from the original DDL.\n\n";
        if (file.write(header)!=header.size()) fail(file.errorString());
        writeIgnite3Sql(file,script,context.cancel);
        if (context.cancel->load()) fail("导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

TableTaskResult exportIgnite3Table(Database& db,const TableTask& task,const TaskContext& context) {
    TableTaskResult result;
    const auto& cancel=context.cancel;
    const auto table=readIgnite3Table(db,task.node,cancel,true);
    // Ignite SQL projects timestamps as milliseconds even when its record API stores nanoseconds.
    if (task.withData && std::any_of(table.columns.cbegin(),table.columns.cend(),[](const auto& column) {
        return !ignite3SqlTemporalPrecisionSupported(column.type);
    })) fail("Ignite 3 SQL 读取会截断亚毫秒时间字段。可以导出表结构，或使用原生记录 API 备份数据。");
    const auto script=ignite3TableScript(table,table.node);
    if (task.path.isEmpty()) fail("请选择输出文件。");
    QSaveFile file(task.path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    const QByteArray header="-- Apache Ignite 3. Configure the referenced distribution zone and storage profile before replay.\n"
        "-- The Ignite 3.1 SQL catalog does not report field defaults. Supply defaults from the original DDL.\n\n";
    if (file.write(header)!=header.size()) fail(file.errorString());
    writeIgnite3Sql(file,script,cancel);
    if (task.withData) {
        const auto fields=ignite3FieldNames(table);
        const auto columnList=formatIdentifierList(fields,kind);
        const auto ordering=formatIdentifierList(keyNames(table),kind);
        auto rows=db.execute("SELECT "+columnList+" FROM "+tableName(table.node)+" ORDER BY "+ordering,
            {qBound(1,task.maxRows,100000),48*1024*1024,1024*1024,true},cancel);
        checkIgnite3Result(rows,cancel);
        if (rows.columns!=fields) fail("Ignite 3 表字段在读取期间发生变化。");
        rows.columnTypes.clear();
        for (const auto& field:table.columns) rows.columnTypes<<field.type;
        const auto sql=exportInsertRows(rows,kind,table.node.schema,table.node.object,cancel);
        if (file.write(sql)!=sql.size()) fail(file.errorString());
        result.rows=rows.rows.size();
    }
    verifyIgnite3Table(db,table,cancel);
    if (cancel->load()) fail("导出已停止。");
    if (!file.commit()) fail(file.errorString());
    result.applied=true;
    result.report=task.withData ? QString("已导出 Ignite 3 表结构和 %1 行。").arg(result.rows) :
        "已导出 Ignite 3 表结构。";
    result.report+=" 字段默认值请根据原始 DDL 补充。";
    return result;
}

TableTaskResult copyIgnite3Table(Database& db,const TableTask& task,const TaskContext& context) {
    TableTaskResult result;
    const auto& cancel=context.cancel;
    bool created=false,writing=false,transaction=false,committing=false;
    try {
        const auto source=readIgnite3Table(db,task.node,cancel,true);
        auto target=source.node;
        target.object=target.name=task.targetName;
        target.key.clear();
        if (source.node.object==target.object || !ignite3TableId(db,target,cancel).isEmpty())
            fail("目标表名称已存在。");
        const auto script=ignite3TableScript(source,target);
        verifyIgnite3Table(db,source,cancel);
        for (int i=0;i<script.size();++i) {
            if (cancel->load()) fail("复制已停止。");
            writing=true;
            const auto response=db.execute(script[i],{1,8192,4096},cancel);
            writing=response.executionUnknown || response.cancelled || cancel->load();
            checkIgnite3Result(response,cancel);
            created=true;
            if (context.report) context.report({i+1,script.size(),TaskUnit::Items,"正在复制 Ignite 3 表结构"});
        }
        const auto destination=readIgnite3Table(db,target,cancel,true);
        if (destination.node.key==source.node.key || !sameIgnite3Layout(source,destination))
            fail("目标表结构与提交的定义不符。");
        verifyIgnite3Table(db,source,cancel);
        if (task.action==TableAction::CopyData) {
            const auto begin=db.transaction(TransactionAction::Begin,cancel);
            transaction=begin.error.isEmpty() && !begin.cancelled && !begin.executionUnknown;
            checkIgnite3Result(begin,cancel);
            if (ignite3TableId(db,source.node,cancel)!=source.node.key ||
                ignite3TableId(db,destination.node,cancel)!=destination.node.key)
                fail("复制事务中的表身份发生变化。");
            const auto fields=formatIdentifierList(ignite3FieldNames(source),kind);
            const auto insert=db.execute("INSERT INTO "+tableName(destination.node)+" ("+fields+") SELECT "+
                fields+" FROM "+tableName(source.node),{1,8192,4096},cancel);
            checkIgnite3Result(insert,cancel);
            committing=true;
            const auto commit=db.transaction(TransactionAction::Commit,cancel);
            checkIgnite3Result(commit,cancel);
            transaction=false;
            committing=false;
            result.rows=insert.affectedRows;
        }
        result.applied=true;
        result.report=task.action==TableAction::CopyData ?
            QString("已复制 Ignite 3 表结构和 %1 行。").arg(result.rows) : "已复制 Ignite 3 表结构。";
        result.report+=" 字段默认值请根据原始 DDL 补充。";
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.commitUnknown=writing || committing;
        result.partial=created;
        if (transaction && !committing && db.healthy()) {
            try {
                const auto rollback=db.transaction(TransactionAction::Rollback,cancellation());
                result.rolledBack=rollback.error.isEmpty() && !rollback.cancelled && !rollback.executionUnknown;
            } catch (const std::exception&) {}
        }
        if (created) result.error+="\n已保留新建的目标表，请核对目录。";
    }
    return result;
}

QStringList ignite3TableChanges(const TableDefinition& before, const TableDefinition& after) {
    if (after.node.schema.isEmpty() || isSystemCatalogNode(kind,after.node)) fail("请选择 Ignite 3 用户 Schema。");
    if (!after.comment.isEmpty() || !after.engine.isEmpty() || !after.charset.isEmpty() ||
        !after.collation.isEmpty() || !after.rowFormat.isEmpty() || !after.tablespace.isEmpty())
        fail("Ignite 3 表使用分布区和存储配置项，不能填写其他数据库的表选项。");
    if (!before.exists) {
        if (!after.objects.isEmpty()) fail("请先创建表，再保存辅助索引。");
        return {ignite3CreateTable(after)};
    }
    if (before.node.schema!=after.node.schema || before.node.object!=after.node.object ||
        keyNames(before)!=keyNames(after))
        fail("Ignite 3 当前版本不支持重命名表或修改已有表的主键。");
    for (const auto& field:QStringList{"ignite3Zone","ignite3StorageProfile","ignite3Colocate",
                                      "ignite3PrimaryMethod","ignite3PrimaryExpression"}) {
        if (before.node.tableProperties.value(field)!=after.node.tableProperties.value(field))
            fail("Ignite 3 已有表的分布区、共置列和主键类型无法原位修改。");
    }
    const auto prefix="ALTER TABLE "+tableName(before.node)+" ";
    QStringList added,dropped,changes,kept,requestedOrder;
    QSet<QString> sources,names;
    bool sawNew=false;
    for (const auto& field:after.columns) {
        if (names.contains(field.name)) fail("Ignite 3 字段名称不能重复。");
        names.insert(field.name);
        const auto sql=columnSql(field);
        if (field.originalName.isEmpty()) {
            sawNew=true;
            added<<sql;
            continue;
        }
        if (sawNew || field.name!=field.originalName || sources.contains(field.originalName))
            fail("Ignite 3 新字段只能追加，已有字段不能移动或改名。");
        sources.insert(field.originalName);
        requestedOrder<<field.originalName;
        const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& col) {
            return col.name==field.originalName;
        });
        if (old==before.columns.cend()) fail("Ignite 3 字段目录已变化，请重新读取。");
        if (old->nullable && !field.nullable)
            fail("Ignite 3 不能给已有字段新增 NOT NULL 约束。");
        const auto alter=prefix+"ALTER COLUMN "+ignite3Identifier(field.name);
        if (field.type.compare(old->type,Qt::CaseInsensitive)!=0) {
            changes<<alter+" SET DATA TYPE "+field.type.simplified().toUpper()+
                (field.nullable==old->nullable ? "" : field.nullable ? " NULL" : " NOT NULL")+
                (field.defaultExpression.isEmpty() ? "" : " DEFAULT "+field.defaultExpression);
        } else {
            if (field.nullable!=old->nullable) changes<<alter+(field.nullable ? " DROP NOT NULL" : " SET NOT NULL");
            if (field.defaultExpression!=old->defaultExpression)
                changes<<alter+(field.defaultExpression.isEmpty() ? " DROP DEFAULT" : " SET DEFAULT "+field.defaultExpression);
        }
    }
    for (const auto& field:before.columns) {
        if (sources.contains(field.name)) kept<<field.name;
        else dropped<<ignite3Identifier(field.name);
    }
    if (kept!=requestedOrder) fail("Ignite 3 不能调整已有字段顺序。");
    if (!added.isEmpty()) changes<<prefix+"ADD COLUMN ("+added.join(", ")+")";
    if (!dropped.isEmpty()) changes<<prefix+"DROP COLUMN ("+dropped.join(", ")+")";

    QSet<QString> existingIndexes, requestedIndexes;
    QStringList replacementSql;
    for (const auto& index:after.objects) {
        if (requestedIndexes.contains(index.name)) fail("Ignite 3 索引名称不能重复。");
        requestedIndexes.insert(index.name);
    }
    for (const auto& index:before.objects) {
        const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& item) {
            return item.originalName==index.name;
        });
        if (replacement==after.objects.cend()) {
            if (!index.enabled || !index.protectedReason.isEmpty()) fail("等待 Ignite 3 索引可用后再删除。");
            changes<<"DROP INDEX "+ignite3Identifier(before.node.schema)+"."+ignite3Identifier(index.name);
        } else if (*replacement!=index) {
            if (replacement->name==index.name) fail("请为替代索引选择新名称。");
            if (!index.enabled || !index.protectedReason.isEmpty()) fail("等待 Ignite 3 索引可用后再编辑。");
            if (!replacementSql.isEmpty()) fail("请每次编辑一个 Ignite 3 索引。");
            if (std::any_of(before.objects.cbegin(),before.objects.cend(),[&](const auto& item) {
                return item.name==replacement->name;
            })) fail("替代索引的名称已经存在。");
            replacementSql<<ignite3IndexSql(after.node,*replacement,&names)
                <<"DROP INDEX "+ignite3Identifier(before.node.schema)+"."+ignite3Identifier(index.name);
        }
        existingIndexes.insert(index.name);
    }
    for (const auto& index:after.objects) {
        if (index.originalName.isEmpty()) {
            if (existingIndexes.contains(index.name)) fail("Ignite 3 索引名称已经存在。");
            changes<<ignite3IndexSql(after.node,index,&names);
        } else if (!existingIndexes.contains(index.originalName)) {
            fail("Ignite 3 索引目录已变化，请重新读取。");
        }
    }
    if (changes.size()>1 || (!changes.isEmpty() && !replacementSql.isEmpty()))
        fail("Ignite 3 结构变更分别提交，请每次保存一项修改。");
    return replacementSql.isEmpty() ? changes : replacementSql;
}

}
