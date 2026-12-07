#include "quesail/cnosdb.hpp"
#include "quesail/result_export.hpp"
#include "table_design_internal.hpp"

#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto driver=DatabaseKind::CnosDb;
using design::fail;

bool absent(const QVariant& value) { return !value.isValid() || value.isNull(); }

QString textLiteral(QString value) {
    if (value.contains(QChar::Null)) fail("CnosDB 文本不能包含空字符");
    return "'"+value.replace("'","''")+"'";
}

bool timestamp(const TableColumn& column) { return column.attributes=="TIME"; }
bool tag(const TableColumn& column) { return column.attributes=="TAG"; }
bool field(const TableColumn& column) { return column.attributes=="FIELD"; }

QueryResult read(Database& db,const QString& sql,const Cancellation& cancel,int maximum=10000) {
    if (cancel->load()) fail("已停止 CnosDB 操作");
    const auto result=db.execute(sql,{maximum,32*1024*1024,1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("已停止 CnosDB 操作");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

void complete(const QueryResult& result) {
    if (result.truncated || result.cellTruncated || result.executionUnknown)
        fail("CnosDB 返回的数据或目录不完整");
}

CatalogNode child(const CatalogNode& parent,const QString& kind,const QString& name,bool expandable=false) {
    CatalogNode node;
    node.kind=kind;
    node.name=name;
    node.database=kind=="database"?name:parent.database;
    node.object=parent.object;
    node.expandable=expandable;
    node.tableProperties=parent.tableProperties;
    return node;
}

QString tenant(const ConnectionProfile& profile) {
    return profile.cnosTenant.isEmpty()?QString("cnosdb"):profile.cnosTenant;
}

QString relationFilter(const ConnectionProfile& profile, const CatalogNode& node) {
    return " WHERE tenant_name = "+textLiteral(tenant(profile))+" AND database_name = "+textLiteral(node.database);
}

QueryResult readTableDirectory(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                               const Cancellation& cancel,bool exact) {
    const auto where=exact?" AND table_name = "+textLiteral(node.object):QString{};
    return read(db,"SELECT table_name, table_engine FROM information_schema.tables WHERE table_tenant = "+
        textLiteral(tenant(profile))+" AND table_database = "+textLiteral(node.database)+where+" ORDER BY table_name",
        cancel,exact?2:10000);
}

QString columnCodec(const TableColumn& column) {
    const auto codec=column.collation.trimmed().toUpper();
    if (codec.isEmpty() || codec=="DEFAULT") return "DEFAULT";
    static const QSet<QString> supported{"NULL","SNAPPY","GZIP","BZIP","BZIP2","DEFLATE","LZ4","ZSTD",
        "ZLIB","ZST","DELTA","GORILLA","QUANTILE","BITPACK","RLE","Pco","PCO"};
    if (!supported.contains(codec)) fail("CnosDB 未识别的字段编码："+codec);
    return codec;
}

QString fieldDefinition(const TableColumn& column) {
    static const QSet<QString> supported{"BIGINT","BIGINT UNSIGNED","DOUBLE","STRING","BOOLEAN"};
    const auto type=cnosDbColumnType(column.type);
    if (!supported.contains(type)) fail("请选择 CnosDB 支持的字段类型");
    return cnosDbIdentifier(column.name)+" "+type+" CODEC("+columnCodec(column)+")";
}

QString createTable(const TableDefinition& schema) {
    QStringList fields,tags;
    QSet<QString> names;
    for (const auto& field:schema.columns) {
        const auto name=field.name.toCaseFolded();
        if (names.contains(name)) fail("CnosDB 字段名称重复");
        names.insert(name);
        if (timestamp(field)) continue;
        if (name=="time") fail("CnosDB 自动管理 time 列");
        if (tag(field)) tags<<cnosDbIdentifier(field.name);
        else fields<<fieldDefinition(field);
    }
    if (fields.isEmpty()) fail("请为 CnosDB 表定义至少一个数据字段");
    if (!tags.isEmpty()) fields<<"TAGS ("+tags.join(", ")+")";
    return "CREATE TABLE "+cnosDbName(schema.node)+" ("+fields.join(", ")+")";
}

QStringList columnNames(const TableDefinition& schema) {
    QStringList names;
    for (const auto& column:schema.columns) names<<cnosDbIdentifier(column.name);
    return names;
}
} // namespace

QString cnosDbIdentifier(const QString& value) {
    design::name(value);
    if (value.contains(QChar::Null) || value.contains('\r') || value.contains('\n'))
        fail("CnosDB 标识符含有无效字符");
    return quoteIdentifier(value,driver);
}

QString cnosDbName(const CatalogNode& node) {
    return cnosDbIdentifier(node.database)+'.'+cnosDbIdentifier(node.object);
}

QString cnosDbColumnType(const QString& nativeType) {
    const auto type=nativeType.simplified().toUpper();
    if (type.startsWith("TIMESTAMP") || type.startsWith("TIME(")) return "TIMESTAMP";
    if (type=="INT64") return "BIGINT";
    if (type=="UINT64" || type=="UNSIGNED") return "BIGINT UNSIGNED";
    if (type=="UTF8" || type=="LARGEUTF8" || type=="VARCHAR") return "STRING";
    if (type=="FLOAT64") return "DOUBLE";
    if (type=="BOOL") return "BOOLEAN";
    return type;
}

QString cnosDbLiteral(const QVariant& value,const QString& requested) {
    if (absent(value)) return "NULL";
    auto type=cnosDbColumnType(requested);
    if (type.isEmpty()) {
        if (value.userType()==QMetaType::ULongLong) type="BIGINT UNSIGNED";
        else if (value.userType()==QMetaType::LongLong || value.userType()==QMetaType::Int ||
                 value.userType()==QMetaType::UInt) type="BIGINT";
        else if (value.userType()==QMetaType::Double || value.userType()==QMetaType::Float) type="DOUBLE";
        else if (value.userType()==QMetaType::Bool) type="BOOLEAN";
    }
    const auto text=value.toString();
    const auto number=text.trimmed();
    bool valid=false;
    if (type=="BIGINT") {
        const auto integer=number.toLongLong(&valid);
        if (!valid) fail("请输入有效的 CnosDB BIGINT");
        return QString::number(integer);
    }
    if (type=="BIGINT UNSIGNED") {
        const auto integer=number.toULongLong(&valid);
        if (!valid || number.startsWith('-')) fail("请输入有效的 CnosDB 无符号整数");
        return "arrow_cast("+textLiteral(QString::number(integer))+", 'UInt64')";
    }
    if (type=="DOUBLE") {
        const auto real=number.toDouble(&valid);
        if (!valid || !std::isfinite(real)) fail("请输入有效的 CnosDB 浮点数");
        return QString::number(real,'g',17);
    }
    if (type=="BOOLEAN") {
        if (number=="1" || number.compare("true",Qt::CaseInsensitive)==0) return "TRUE";
        if (number=="0" || number.compare("false",Qt::CaseInsensitive)==0) return "FALSE";
        fail("请输入 CnosDB 布尔值");
    }
    if (type=="TIMESTAMP") {
        static const QRegularExpression iso(
            R"(\A[0-9]{4}-[0-9]{2}-[0-9]{2}[ T][0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?(?:Z|[+-][0-9]{2}:[0-9]{2})?\z)");
        if (!iso.match(number).hasMatch()) fail("请输入包含秒的 CnosDB ISO 时间戳");
        return textLiteral(number);
    }
    if (value.userType()==QMetaType::QByteArray) fail("CnosDB 二进制值需要手写原生 SQL");
    return textLiteral(text);
}

QString cnosDbDefinitionSql(const CatalogNode& node) {
    return node.kind=="database" ? "DESCRIBE DATABASE "+cnosDbIdentifier(node.database) :
        "DESCRIBE TABLE "+cnosDbName(node);
}

CatalogResult loadCnosDbCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                               const Cancellation& cancel) {
    CatalogResult out;
    try {
        if (cancel->load()) { out.cancelled=true; return out; }
        if (parent.kind=="database") {
            out.nodes<<child(parent,"tables","表",true);
            out.nodes<<child(parent,"cnosStreams","流表",true);
            return out;
        }
        if (parent.kind=="table" || parent.kind=="cnosStream") {
            out.nodes<<child(parent,"columns","字段与标签",true);
            return out;
        }
        if (parent.kind=="columns") {
            const auto schema=readCnosDbTable(db,profile,parent,cancel,false);
            for (const auto& column:schema.columns) {
                auto node=child(parent,"column",column.name);
                node.key=column.name;
                node.detail=column.type+" · "+column.attributes;
                out.nodes<<std::move(node);
            }
            return out;
        }
        if (parent.kind=="connection") {
            const auto rows=read(db,"SHOW DATABASES",cancel);
            out.truncated=rows.truncated || rows.cellTruncated;
            for (const auto& row:rows.rows)
                if (!row.value(0).toString().isEmpty()) out.nodes<<child(parent,"database",row[0].toString(),true);
            out.serverVersion=db.serverVersion();
            out.detectedVersion=detectVersion(driver,out.serverVersion);
            return out;
        }
        if (parent.kind=="tables" || parent.kind=="cnosStreams") {
            const auto rows=readTableDirectory(db,profile,parent,cancel,false);
            out.truncated=rows.truncated || rows.cellTruncated;
            for (const auto& row:rows.rows) {
                const auto engine=row.value(1).toString().toUpper();
                const bool stream=engine.contains("STREAM");
                if ((parent.kind=="cnosStreams")!=stream || row.value(0).toString().isEmpty()) continue;
                auto node=child(parent,stream?"cnosStream":"table",row[0].toString(),true);
                node.object=node.name;
                node.detail=engine;
                out.nodes<<std::move(node);
            }
        }
    } catch (const std::exception& error) {
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(error.what());
    }
    return out;
}

TableDefinition readCnosDbTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                               const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=node;
    const auto scope=relationFilter(profile,node)+" AND table_name = "+textLiteral(node.object);
    const auto info=readTableDirectory(db,profile,node,cancel,true);
    complete(info);
    if (info.rows.size()!=1) fail("CnosDB 未返回所选表");
    if (info.rows.front().value(0).toString()!=node.object) fail("CnosDB 返回的表与目标不一致");
    table.engine=info.rows.front().value(1).toString().toUpper();
    table.node.detail=table.engine;
    const auto result=read(db,"SELECT column_name, data_type, column_type, is_nullable, compression_codec "
        "FROM information_schema.columns"+scope+" ORDER BY ordinal_position",cancel);
    complete(result);
    for (const auto& row:result.rows) {
        TableColumn column;
        column.name=column.originalName=row.value(0).toString();
        column.type=cnosDbColumnType(row.value(1).toString());
        column.attributes=row.value(2).toString().toUpper();
        column.nullable=row.value(3).toString().compare("true",Qt::CaseInsensitive)==0;
        column.collation=row.value(4).toString();
        if (timestamp(column) || (column.name=="time" && column.type=="TIMESTAMP")) {
            column.attributes="TIME";
            column.primaryKey=1;
            column.nullable=false;
        } else if (tag(column)) column.primaryKey=2;
        if (!column.name.isEmpty()) table.columns<<std::move(column);
    }
    if (table.columns.isEmpty()) fail("CnosDB 未返回字段目录");
    table.exists=true;
    table.detailsLoaded=details;
    table.node.tableProperties["cnosDataGrid"]=true;
    if (details && table.engine=="TSKV") table.rawSql=createTable(table);
    return table;
}

QString cnosDbSelect(const TableDefinition& schema,const QString& where,const QStringList& order,int limit,qint64 offset) {
    auto sql="SELECT "+columnNames(schema).join(", ")+" FROM "+cnosDbName(schema.node);
    if (!where.isEmpty()) sql+=" WHERE "+where;
    if (!order.isEmpty()) sql+=" ORDER BY "+order.join(", ");
    if (limit>0) sql+=QString(" LIMIT %1 OFFSET %2").arg(limit).arg(offset);
    return sql;
}

void cnosDbTypeRows(QueryResult& result,const TableDefinition& schema) {
    QStringList expected,types;
    for (const auto& column:schema.columns) {
        expected<<column.name;
        types<<column.type;
    }
    if (expected!=result.columns) fail("CnosDB 结果字段与表目录不一致");
    result.columnTypes=types;
    for (auto& row:result.rows) {
        if (row.size()!=types.size()) fail("CnosDB 结果记录不完整");
        for (int index=0;index<types.size();++index) {
            auto& value=row[index];
            if (absent(value)) continue;
            const auto& type=types[index];
            bool valid=false;
            if (type=="BIGINT") {
                const auto number=value.toLongLong(&valid);
                if (!valid) fail("CnosDB 返回了无效的 BIGINT");
                value=number;
            } else if (type=="BIGINT UNSIGNED") {
                const auto number=value.toULongLong(&valid);
                if (!valid) fail("CnosDB 返回了无效的 UNSIGNED");
                value=number;
            } else if (type=="DOUBLE") {
                const auto number=value.toDouble(&valid);
                if (valid && std::isfinite(number)) value=number;
            } else if (type=="BOOLEAN") {
                const auto text=value.toString().toLower();
                if (text!="true" && text!="false" && value.userType()!=QMetaType::Bool)
                    fail("CnosDB 返回了无效布尔值");
                value=text=="true";
            }
        }
    }
}

bool cnosDbCanWrite(const ConnectionProfile& profile,const TableDefinition& schema) {
    return profile.driver==driver && !profile.readOnly && !profile.http.enabled && schema.exists &&
        schema.engine=="TSKV" && schema.node.kind=="table" && !isSystemCatalogNode(driver,schema.node) &&
        std::count_if(schema.columns.cbegin(),schema.columns.cend(),timestamp)==1 &&
        std::any_of(schema.columns.cbegin(),schema.columns.cend(),field);
}

QStringList cnosDbTableChanges(const TableDefinition& before,const TableDefinition& after) {
    if (after.node.kind!="table" || isSystemCatalogNode(driver,after.node) || !after.objects.isEmpty())
        fail("请选择 CnosDB 用户时序表");
    if (!before.exists) return {createTable(after)};
    if (before.engine!="TSKV" || before.node.database!=after.node.database || before.node.object!=after.node.object)
        fail("请选择同一张 CnosDB 时序表");
    const auto prefix="ALTER TABLE "+cnosDbName(after.node)+' ';
    QStringList operations, dropped;
    QSet<QString> names;
    for (const auto& column:after.columns) {
        const auto name=column.name.toCaseFolded();
        if (names.contains(name)) fail("CnosDB 字段名称重复");
        names.insert(name);
    }
    for (const auto& original:before.columns) {
        const auto current=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& column) {
            return column.originalName==original.name;
        });
        if (current==after.columns.cend()) {
            if (timestamp(original) || tag(original)) fail("CnosDB 时间列及标签不能删除");
            dropped<<prefix+"DROP "+cnosDbIdentifier(original.name);
            continue;
        }
        if (current->attributes!=original.attributes || current->type!=original.type ||
            (timestamp(original) && (current->name!=original.name || current->collation!=original.collation)))
            fail("CnosDB 时间列和字段类别固定，已有字段只支持重命名或调整编码");
        if (current->name!=original.name)
            operations<<prefix+"RENAME COLUMN "+cnosDbIdentifier(original.name)+" TO "+cnosDbIdentifier(current->name);
        if (current->collation!=original.collation) {
            if (!field(original)) fail("CnosDB 仅支持调整数据字段编码");
            operations<<prefix+"ALTER "+cnosDbIdentifier(current->name)+" SET CODEC("+columnCodec(*current)+')';
        }
    }
    for (const auto& column:after.columns) {
        if (!column.originalName.isEmpty()) continue;
        if (timestamp(column) || column.name.compare("time",Qt::CaseInsensitive)==0) fail("CnosDB 已有内置时间列");
        operations<<prefix+(tag(column)?"ADD TAG "+cnosDbIdentifier(column.name):"ADD FIELD "+fieldDefinition(column));
    }
    if (std::none_of(after.columns.cbegin(),after.columns.cend(),[](const auto& column) {
        return !timestamp(column) && !tag(column);
    })) fail("CnosDB 表需要保留至少一个数据字段");
    return operations+dropped;
}

namespace {
QString match(const TableColumn& column,const QVariant& value) {
    const auto name=cnosDbIdentifier(column.name);
    if (absent(value)) return name+" IS NULL";
    return name+" = "+cnosDbLiteral(value,column.type);
}

QStringList lookupKey(const TableDefinition& table,const QVector<QVariant>& values) {
    QStringList times, tags;
    for (int index=0;index<table.columns.size();++index) {
        const auto& column=table.columns[index];
        if (!column.primaryKey) continue;
        if (timestamp(column) && absent(values[index])) fail("请提供 CnosDB 时间戳");
        (timestamp(column)?times:tags)<<match(column,values[index]);
    }
    if (times.size()!=1) fail("CnosDB 记录缺少时间戳");
    // The DELETE planner reduces tag and time domains independently.
    if (!tags.isEmpty()) times.prepend("("+tags.join(" AND ")+')');
    return times;
}

QString insertSql(const TableDefinition& table,const QVector<QVariant>& values) {
    QStringList fields,params;
    bool hasField=false;
    for (int index=0;index<table.columns.size();++index) {
        const auto& column=table.columns[index];
        if (absent(values[index]) && !timestamp(column)) continue;
        hasField|=field(column);
        fields<<cnosDbIdentifier(column.name);
        params<<cnosDbLiteral(values[index],column.type);
    }
    if (!hasField) fail("CnosDB 插入至少需要一个已赋值的数据字段");
    return "INSERT INTO "+cnosDbName(table.node)+" ("+fields.join(", ")+") VALUES ("+params.join(", ")+')';
}

bool rowMatches(const TableDefinition& table,const QVector<QVariant>& expected,const QVector<QVariant>& actual) {
    if (expected.size()!=actual.size() || actual.size()!=table.columns.size()) return false;
    for (int index=0;index<actual.size();++index)
        if (cnosDbLiteral(expected[index],table.columns[index].type)!=cnosDbLiteral(actual[index],table.columns[index].type))
            return false;
    return true;
}

struct RowWrite {
    const DataRowChange* source;
    QString key;
    QStringList commands;
};

RowWrite buildWrite(const TableDefinition& table,const DataRowChange& change) {
    const bool added=change.state==DataRowState::Inserted;
    if (change.values.size()!=table.columns.size() ||
        (!added && change.original.size()!=table.columns.size()) || !change.defaulted.isEmpty())
        fail("CnosDB 记录字段或默认值无效");
    const auto key=lookupKey(table,added?change.values:change.original);
    RowWrite write{&change,key.join(" AND "),{}};
    const auto target=cnosDbName(table.node);
    if (added) write.commands<<insertSql(table,change.values);
    else if (change.state==DataRowState::Deleted) {
        for (int index=0;index<table.columns.size();++index)
            if (tag(table.columns[index]) && absent(change.original[index]))
                fail("CnosDB 删除条件不支持空标签，无法精确定位该条记录");
        write.commands<<"DELETE FROM "+target+" WHERE "+write.key;
    }
    else {
        QStringList before=key, assignments;
        for (int index=0;index<table.columns.size();++index) {
            const auto& column=table.columns[index];
            if (column.primaryKey) {
                if (cnosDbLiteral(change.original[index],column.type)!=cnosDbLiteral(change.values[index],column.type))
                    fail("请保留原始的 CnosDB 时间戳和序列标签");
                continue;
            }
            if (!field(column)) fail("CnosDB 只通过此处修改数据字段");
            before<<match(column,change.original[index]);
            if (!change.touched.contains(index)) continue;
            const auto name=cnosDbIdentifier(column.name);
            if (absent(change.values[index])) {
                if (!absent(change.original[index]))
                    fail("CnosDB 的 NULL 更新保留已有值，不能清空单个字段");
            } else assignments<<name+" = "+cnosDbLiteral(change.values[index],column.type);
        }
        if (!assignments.isEmpty())
            write.commands<<"UPDATE "+target+" SET "+assignments.join(", ")+" WHERE "+before.join(" AND ");
    }
    return write;
}

void writeBytes(QIODevice& device,const QByteArray& bytes,const TaskContext& task) {
    if (task.cancel->load()) fail("已停止 CnosDB 导出");
    if (device.write(bytes)!=bytes.size()) fail(device.errorString());
}
} // namespace

DataCommitResult writeCnosDbRows(Database& db,const ConnectionProfile& profile,const TableDefinition& baseline,
                                const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult out;
    bool wrote=false;
    try {
        if (changes.isEmpty()) return out;
        if (!cnosDbCanWrite(profile,baseline) || changes.size()>1000) fail("请选择可编辑的 CnosDB 时序表");
        const auto schema=readCnosDbTable(db,profile,baseline.node,cancel,false);
        if (!cnosDbCanWrite(profile,schema) || schema.columns!=baseline.columns)
            fail("CnosDB 原表结构已变化，请重新加载");
        QVector<RowWrite> writes;
        QSet<QString> seen;
        for (const auto& change:changes) {
            if (change.state==DataRowState::Clean) continue;
            auto write=buildWrite(schema,change);
            if (seen.contains(write.key)) fail("同一时点和序列有多项变更");
            seen.insert(write.key);
            if (!write.commands.isEmpty()) writes<<std::move(write);
        }
        for (const auto& write:writes) {
            const auto state=write.source->state;
            auto current=read(db,cnosDbSelect(schema,write.key,{},2,0),cancel,2);
            complete(current);
            cnosDbTypeRows(current,schema);
            if (state==DataRowState::Inserted) {
                if (!current.rows.isEmpty()) fail("CnosDB 该序列和时间戳已有记录");
            } else if (current.rows.size()!=1 || !rowMatches(schema,write.source->original,current.rows.front()))
                fail("CnosDB 记录已变化，请刷新后重新编辑");
            for (const auto& sql:write.commands) {
                if (cancel->load()) fail("已停止 CnosDB 写入");
                const auto result=db.execute(sql,{2},cancel);
                if (result.cancelled || result.executionUnknown) {
                    out.commitUnknown=true;
                    fail("CnosDB 写入结果待确认，请刷新目录或数据");
                }
                if (!result.error.isEmpty()) fail(result.error);
                wrote=true;
                if (sql.startsWith("UPDATE ") && result.columns==QStringList{"rows"} && result.affectedRows!=1)
                    fail("当前记录已变化，请重新加载核对");
            }
            if (state==DataRowState::Inserted) ++out.inserted;
            else if (state==DataRowState::Deleted) ++out.deleted;
            else ++out.updated;
        }
    } catch (const std::exception& error) {
        out.cancelled=cancel->load();
        out.commitUnknown|=wrote;
        out.error=QString::fromUtf8(error.what());
        if (wrote)
            out.error+=QString("。已完整提交 %1 行，当前行请刷新核对。").arg(out.inserted+out.updated+out.deleted);
    }
    return out;
}

QString exportCnosDbSql(const ConnectionProfile& profile,const CatalogNode& scope,const QString& path,
                         const TaskContext& task,bool data) {
    try {
        if ((scope.kind!="table" && scope.kind!="database") || isSystemCatalogNode(driver,scope))
            fail("请选择 CnosDB 用户库或表");
        auto connection=profile;
        connection.database=scope.database;
        connection.advanced.initialSql.clear();
        auto db=connectDatabase(connection);
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        writeBytes(output,"-- Quesail CnosDB SQL export\n\n",task);
        QVector<CatalogNode> tables{scope};
        if (scope.kind=="database") {
            const auto metadata=read(*db,"SELECT ttl, precision FROM information_schema.databases"+
                relationFilter(profile,scope),task.cancel,2);
            complete(metadata);
            if (metadata.rows.size()!=1) fail("CnosDB 未返回数据库属性");
            const auto& row=metadata.rows.front();
            const auto precision=row.value(1).toString().toUpper();
            if (!QStringList{"MS","US","NS"}.contains(precision)) fail("CnosDB 未返回可识别的时间精度");
            auto ddl="CREATE DATABASE "+cnosDbIdentifier(scope.database)+" WITH PRECISION "+textLiteral(precision);
            const auto ttl=row.value(0).toString();
            if (!ttl.isEmpty() && ttl!="INF") ddl+=" TTL "+textLiteral(ttl);
            writeBytes(output,ddl.toUtf8()+";\n\n",task);
            auto folder=scope;
            folder.kind="tables";
            const auto catalog=loadCnosDbCatalog(*db,connection,folder,task.cancel);
            if (catalog.cancelled || catalog.truncated || !catalog.error.isEmpty())
                fail(catalog.error.isEmpty()?"CnosDB 表目录未完整读取":catalog.error);
            tables=catalog.nodes;
        }
        qint64 records=0;
        for (const auto& node:tables) {
            auto schema=readCnosDbTable(*db,profile,node,task.cancel,true);
            if (schema.rawSql.isEmpty()) fail("当前 CnosDB 表类型需要使用服务端原生备份");
            writeBytes(output,schema.rawSql.toUtf8()+";\n",task);
            if (!data) continue;
            QStringList order;
            for (const auto& column:schema.columns)
                if (column.primaryKey) order<<cnosDbIdentifier(column.name);
            if (order.isEmpty()) fail("CnosDB 缺少可排序的时间戳或标签");
            constexpr auto pageSize=200;
            for (qint64 offset=0;;) {
                auto page=read(*db,cnosDbSelect(schema,{},order,pageSize,offset),task.cancel,pageSize);
                complete(page);
                cnosDbTypeRows(page,schema);
                for (const auto& row:page.rows) writeBytes(output,insertSql(schema,row).toUtf8()+";\n",task);
                offset+=page.rows.size();
                records+=page.rows.size();
                if (task.report) task.report({records,0,TaskUnit::Rows,"正在导出 CnosDB 数据"});
                if (page.rows.size()<pageSize) break;
            }
        }
        if (task.cancel->load() || !output.commit()) fail("无法完成 CnosDB SQL 导出");
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

} // namespace quesail
