#include "ignite3_objects.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/database_tools.hpp"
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
    return result.rows.size()==1 && ok && id>0 ? QString::number(id) : QString{};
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

bool ignite3WritableColumn(const TableColumn& column) {
    if (!ignite3ScalarColumn(column)) return false;
    static const QRegularExpression timePrecision(R"(\A(?:TIME|TIMESTAMP)\(([4-9])\))");
    // SQL execution represents these values as millisecond timestamps.
    return !timePrecision.match(column.type.simplified().toUpper()).hasMatch();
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
