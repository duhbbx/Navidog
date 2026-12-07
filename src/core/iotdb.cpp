#include "quesail/iotdb.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/result_export.hpp"
#include "table_design_internal.hpp"

#include <algorithm>

#include <QDate>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVersionNumber>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::IoTDb;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString identifier(const QString& value, bool table) {
    design::name(value);
    if (value.contains(QChar::Null) || value.contains('\r') || value.contains('\n'))
        fail("IoTDB 标识符含有无效字符");
    if (table) return quoteIdentifier(value,driver);
    return "`" + QString(value).replace("`","``") + "`";
}

QString stringLiteral(QString value) {
    if (value.contains(QChar::Null)) fail("IoTDB 文本含有空字符");
    return "'" + value.replace("'","''") + "'";
}

QueryResult read(Database& database, const QString& sql, const Cancellation& cancel, int limit=10000) {
    if (cancel->load()) fail("已停止 IoTDB 操作");
    auto result=database.execute(sql,{limit,32*1024*1024,2*1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("已停止 IoTDB 操作");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

void requireComplete(const QueryResult& result) {
    if (result.truncated || result.cellTruncated || result.executionUnknown)
        fail("IoTDB 元数据或查询结果不完整");
}

int fieldIndex(const QueryResult& result, const QString& name, int fallback=-1) {
    for (int index=0; index<result.columns.size(); ++index)
        if (result.columns[index].compare(name,Qt::CaseInsensitive)==0) return index;
    return fallback;
}

QString definitionText(Database& database, const QString& command, const Cancellation& cancel) {
    const auto result=read(database,command,cancel,2);
    requireComplete(result);
    if (result.rows.size()!=1) fail("IoTDB 未返回唯一对象定义");
    const auto source=result.rows.front().constLast().toString().trimmed();
    if (source.isEmpty()) fail("IoTDB 未返回对象定义");
    return source;
}

CatalogNode makeNode(const CatalogNode& parent, const QString& kind, const QString& name, bool expandable=false) {
    CatalogNode node;
    node.kind=kind;
    node.name=name;
    node.database=kind=="database"?name:parent.database;
    node.object=parent.object;
    node.expandable=expandable;
    node.tableProperties=parent.tableProperties;
    return node;
}

bool missingSyntax(const QString& message) {
    return message.startsWith("700:") || message.contains("mismatched input",Qt::CaseInsensitive) ||
        message.contains("no viable alternative",Qt::CaseInsensitive);
}

QueryResult tableDirectory(Database& db, const QString& database, const Cancellation& cancel) {
    const auto name=identifier(database,true);
    try { return read(db,"SHOW TABLES DETAILS FROM "+name,cancel); }
    catch (const std::exception& error) {
        if (!missingSyntax(QString::fromUtf8(error.what()))) throw;
        return read(db,"SHOW TABLES FROM "+name,cancel);
    }
}

QRegularExpressionMatch measurementMatch(const QString& path) {
    iotdbPath(path);
    static const QRegularExpression part(R"((?:^|\.)([A-Za-z0-9_]+|`(?:[^`\r\n]|\`\`)+`)$)");
    const auto match=part.match(path);
    if (!match.hasMatch()) fail("IoTDB 测点路径无效");
    return match;
}

bool tableView(const QueryResult& rows, const QVector<QVariant>& row) {
    return row.value(fieldIndex(rows,"TableType")).toString().contains("VIEW",Qt::CaseInsensitive) ||
        row.value(fieldIndex(rows,"Table Type",4)).toString().contains("VIEW",Qt::CaseInsensitive);
}

QString category(const TableColumn& field) {
    return field.attributes.toUpper();
}

bool isTime(const TableColumn& column) { return category(column)=="TIME"; }
bool isTag(const TableColumn& column) { return category(column)=="TAG"; }
bool isField(const TableColumn& column) { return category(column)=="FIELD"; }

QString relationKey(const ConnectionProfile& profile, const CatalogNode& node) {
    return (profile.iotdbTable?"table:":"tree:")+iotdbObjectName(profile,node);
}

bool absent(const QVariant& value) {
    return !value.isValid() || value.isNull();
}

QString schemaColumnName(const ConnectionProfile& profile, const TableColumn& field) {
    return isTime(field) && !profile.iotdbTable ? QString("time") : identifier(field.name,profile.iotdbTable);
}

QStringList schemaColumns(const ConnectionProfile& profile, const TableDefinition& schema, bool select) {
    QStringList fields;
    for (const auto& field:schema.columns) {
        if (select && !profile.iotdbTable && isTime(field)) continue;
        fields << schemaColumnName(profile,field);
    }
    return fields;
}
} // namespace

QString iotdbPath(const QString& path) {
    static const QRegularExpression concrete(R"(\Aroot(?:\.(?:[A-Za-z0-9_]+|`(?:[^`\r\n\x00]|``)+`))+\z)");
    if (path.size()>2048 || !concrete.match(path).hasMatch())
        fail("请输入以 root 开头的 IoTDB 完整路径，名称可以使用反引号");
    return path;
}

QString iotdbNamespaceName(const ConnectionProfile& profile, const QString& database) {
    const auto name=database.trimmed();
    if (profile.iotdbTable) {
        if (name.compare("information_schema",Qt::CaseInsensitive)==0) fail("请选择 IoTDB 用户数据库");
        return identifier(name,true);
    }
    if (name=="root.__system" || name.startsWith("root.__system.")) fail("请选择 IoTDB 用户数据库");
    return iotdbPath(name);
}

QString iotdbObjectName(const ConnectionProfile& profile, const CatalogNode& node) {
    if (profile.iotdbTable)
        return identifier(node.database,true)+'.'+identifier(node.object,true);
    return iotdbPath(node.object);
}

QString iotdbLiteral(const QVariant& value, const QString& requested) {
    if (absent(value)) return "NULL";
    const auto type=requested.trimmed().toUpper();
    const auto text=value.toString();
    if (type=="TIMESTAMP" || type=="INT64" || type=="INT32") {
        bool valid=false;
        const auto number=text.trimmed().toLongLong(&valid);
        if (valid && (type!="INT32" || (number>=INT32_MIN && number<=INT32_MAX))) return QString::number(number);
        fail(type=="TIMESTAMP" ? "请输入 IoTDB 服务端当前精度的整数时间戳" : "请输入有效的 IoTDB 整数");
    }
    if (type=="FLOAT" || type=="DOUBLE") {
        bool valid=false;
        const auto number=text.trimmed().toDouble(&valid);
        if (!valid || !std::isfinite(number)) fail("请输入有限的 IoTDB 浮点数");
        return QString::number(number,'g',17);
    }
    if (type=="BOOLEAN") {
        if (text=="1" || text.compare("true",Qt::CaseInsensitive)==0) return "TRUE";
        if (text=="0" || text.compare("false",Qt::CaseInsensitive)==0) return "FALSE";
        fail("请输入 true 或 false");
    }
    if (type=="BLOB") {
        QByteArray bytes=value.toByteArray();
        if (value.userType()!=QMetaType::QByteArray) {
            if (bytes.startsWith("0x") || bytes.startsWith("\\x")) bytes.remove(0,2);
            static const QRegularExpression hex(R"(\A(?:[0-9a-fA-F]{2})*\z)");
            if (!hex.match(QString::fromLatin1(bytes)).hasMatch()) fail("请输入十六进制 IoTDB BLOB");
            bytes=QByteArray::fromHex(bytes);
        }
        return "X'"+QString::fromLatin1(bytes.toHex())+"'";
    }
    if (type=="DATE") {
        const auto date=QDate::fromString(text,Qt::ISODate);
        if (!date.isValid()) fail("请输入 YYYY-MM-DD 日期");
        return "DATE "+stringLiteral(date.toString(Qt::ISODate));
    }
    return stringLiteral(text);
}

QString iotdbPreviewSql(const ConnectionProfile& profile, const CatalogNode& node) {
    if (node.kind=="iotdbTableDevices") return "SHOW DEVICES FROM "+iotdbObjectName(profile,node)+" LIMIT 100";
    if (node.kind=="iotdbDevices") return "SHOW DEVICES "+iotdbPath(node.database)+".** LIMIT 100";
    if (!profile.iotdbTable && node.kind=="view") {
        const auto path=iotdbPath(node.object);
        const auto match=measurementMatch(path);
        return "SELECT "+match.captured(1)+" FROM "+path.left(match.capturedStart())+" LIMIT 100";
    }
    return "SELECT * FROM "+iotdbObjectName(profile,node)+" LIMIT 100";
}

QString iotdbDefinitionSql(const ConnectionProfile& profile, const CatalogNode& node) {
    if (node.kind=="function") return "SHOW FUNCTIONS";
    if (node.kind=="trigger") return "SHOW TRIGGERS";
    if (node.kind=="database") return profile.iotdbTable ?
        "SHOW CREATE DATABASE "+identifier(node.database,true) : "SHOW DATABASES DETAILS "+iotdbPath(node.database);
    if (profile.iotdbTable)
        return (node.kind=="view"?"SHOW CREATE VIEW ":"SHOW CREATE TABLE ")+iotdbObjectName(profile,node);
    if (node.kind=="view") return "SHOW VIEW "+iotdbPath(node.object);
    return "SHOW TIMESERIES "+iotdbPath(node.object)+".*";
}

CatalogResult loadIoTDbCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& parent,
                               const Cancellation& cancel) {
    CatalogResult out;
    const auto& kind=parent.kind;
    const auto folder=[&](const QString& name,const QString& label) {
        out.nodes<<makeNode(parent,name,label,true);
    };
    try {
        if (cancel->load()) { out.cancelled=true; return out; }
        if (kind=="database") {
            if (profile.iotdbTable) folder("tables","表");
            else folder("iotdbDevices","设备");
            folder("views","视图");
            return out;
        }
        if (kind=="table" || kind=="view" || kind=="iotdbDevice") {
            folder(profile.iotdbTable?"columns":"iotdbMeasurements",profile.iotdbTable?"字段与列类别":"测点");
            if (profile.iotdbTable && kind=="table") folder("iotdbTableDevices","设备");
            return out;
        }
        QueryResult result;
        QString childKind;
        if (kind=="connection") {
            result=read(db,"SHOW DATABASES",cancel);
            childKind="database";
        } else if (profile.iotdbTable && (kind=="tables" || kind=="views")) {
            result=tableDirectory(db,parent.database,cancel);
            childKind=kind=="tables"?"table":"view";
        } else if (kind=="iotdbDevices") {
            result=read(db,"SHOW DEVICES "+iotdbPath(parent.database)+".**",cancel);
            childKind="iotdbDevice";
        } else if (kind=="views") {
            result=read(db,"SHOW VIEW "+iotdbPath(parent.database)+".**",cancel);
            childKind="view";
        } else if (kind=="columns" || kind=="iotdbMeasurements") {
            auto relation=parent;
            relation.kind=parent.tableProperties.value("iotdbRelation",profile.iotdbTable?"table":"iotdbDevice").toString();
            const auto table=readIoTDbTable(db,profile,relation,cancel,false);
            for (const auto& column:table.columns) {
                auto node=makeNode(parent,"column",column.name);
                node.key=column.name;
                node.detail=column.type+" · "+column.attributes;
                node.comment=column.comment;
                out.nodes<<std::move(node);
            }
            return out;
        } else if (kind=="functions") {
            result=read(db,"SHOW FUNCTIONS",cancel);
            childKind="function";
        } else if (kind=="triggers" && !profile.iotdbTable) {
            result=read(db,"SHOW TRIGGERS",cancel);
            childKind="trigger";
        } else return out;
        out.truncated=result.truncated || result.cellTruncated;
        for (const auto& row:result.rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            if (profile.iotdbTable && (kind=="tables" || kind=="views") && (kind=="views")!=tableView(result,row)) continue;
            auto node=makeNode(parent,childKind,name,kind!="functions" && kind!="triggers");
            if (kind!="connection") node.object=name;
            node.detail=row.value(1).toString();
            if (kind=="tables" || (kind=="views" && profile.iotdbTable))
                node.comment=row.value(fieldIndex(result,"Comment",3)).toString();
            if (kind=="functions" && node.detail.contains("BUILTIN",Qt::CaseInsensitive)) continue;
            if (kind=="triggers") node.tableProperties["iotdbTriggerState"]=row.value(3).toString();
            if (kind=="iotdbDevices") node.tableProperties["iotdbAligned"]=row.value(1).toString().compare("true",Qt::CaseInsensitive)==0;
            node.tableProperties["iotdbTable"]=profile.iotdbTable;
            node.tableProperties["iotdbRelation"]=childKind;
            out.nodes<<std::move(node);
        }
        if (kind=="connection") {
            folder("functions","用户自定义函数");
            if (!profile.iotdbTable) folder("triggers","触发器");
            out.serverVersion=db.serverVersion();
            out.detectedVersion=detectVersion(driver,out.serverVersion);
        }
    } catch (const std::exception& error) {
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(error.what());
    }
    return out;
}

TableDefinition readIoTDbTable(Database& database, const ConnectionProfile& profile, const CatalogNode& node,
                              const Cancellation& cancel, bool details) {
    TableDefinition table;
    table.node=node;
    table.node.key=relationKey(profile,node);
    table.node.tableProperties["iotdbTable"]=profile.iotdbTable;
    table.node.tableProperties["iotdbDataGrid"]=true;
    table.engine=profile.iotdbTable?"IoTDB TABLE":"IoTDB TREE";
    const auto name=iotdbObjectName(profile,node);
    if (profile.iotdbTable) {
        if (node.kind=="table") {
            const auto directory=tableDirectory(database,node.database,cancel);
            requireComplete(directory);
            const auto row=std::find_if(directory.rows.cbegin(),directory.rows.cend(),[&](const auto& entry) {
                return entry.value(0).toString()==node.object;
            });
            if (row==directory.rows.cend() || tableView(directory,*row)) fail("IoTDB 未找到所选物理表");
            table.comment=row->value(fieldIndex(directory,"Comment",3)).toString();
        }
        QueryResult columns;
        try { columns=read(database,"DESCRIBE "+name+" DETAILS",cancel); }
        catch (const std::exception& error) {
            if (!missingSyntax(QString::fromUtf8(error.what()))) throw;
            columns=read(database,"DESCRIBE "+name,cancel);
        }
        requireComplete(columns);
        for (const auto& row:columns.rows) {
            TableColumn column;
            column.name=column.originalName=row.value(0).toString();
            column.type=row.value(1).toString();
            column.attributes=row.value(2).toString().toUpper();
            column.comment=row.value(fieldIndex(columns,"Comment",4)).toString();
            column.primaryKey=isTime(column)?1:isTag(column)?2:0;
            column.nullable=!isTime(column);
            if (category(column)=="ATTRIBUTE") column.protectedReason="IoTDB 设备属性由同一设备的所有记录共享";
            if (!column.name.isEmpty()) table.columns<<std::move(column);
        }
        if (details) table.rawSql=definitionText(database,iotdbDefinitionSql(profile,node),cancel);
    } else {
        TableColumn time;
        time.name=time.originalName="Time";
        time.type="TIMESTAMP";
        time.attributes="TIME";
        time.nullable=false;
        time.primaryKey=1;
        table.columns<<time;
        const auto rows=read(database,"SHOW TIMESERIES "+name+(node.kind=="view"?"":".*"),cancel);
        requireComplete(rows);
        if (node.kind=="iotdbDevice") {
            const auto devices=read(database,"SHOW DEVICES "+name,cancel,2);
            requireComplete(devices);
            if (devices.rows.size()!=1 || devices.rows.front().value(0).toString()!=node.object)
                fail("IoTDB 未找到当前设备");
            table.node.tableProperties["iotdbAligned"]=devices.rows.front().value(1).toString().compare("true",Qt::CaseInsensitive)==0;
        }
        for (const auto& row:rows.rows) {
            if (table.node.database.isEmpty()) table.node.database=row.value(2).toString();
            TableColumn column;
            column.name=column.originalName=design::unquote(measurementMatch(row.value(0).toString()).captured(1));
            column.type=row.value(3).toString();
            column.attributes="FIELD";
            if (row.value(10).toString().contains("VIEW",Qt::CaseInsensitive))
                column.protectedReason="逻辑视图测点";
            if (column.name.compare("Time",Qt::CaseInsensitive)==0)
                fail("设备中存在与查询时间列同名的测点");
            table.columns<<std::move(column);
        }
    }
    if (table.columns.isEmpty() || (!profile.iotdbTable && table.columns.size()==1))
        fail("IoTDB 未返回对象字段");
    table.exists=true;
    table.detailsLoaded=details;
    return table;
}

QString iotdbColumnName(const ConnectionProfile& profile, const TableColumn& field) {
    return schemaColumnName(profile,field);
}

QString iotdbSelect(const ConnectionProfile& profile, const TableDefinition& schema, const QString& where,
                    const QStringList& order, int fetch, qint64 offset) {
    auto relation=iotdbObjectName(profile,schema.node);
    if (!profile.iotdbTable && schema.node.kind=="view")
        relation=relation.left(measurementMatch(relation).capturedStart());
    const auto projection=schemaColumns(profile,schema,true);
    if (projection.isEmpty()) fail("IoTDB 缺少可读取的数据字段");
    auto sql="SELECT "+projection.join(", ")+" FROM "+relation;
    if (!where.isEmpty()) sql+=" WHERE "+where;
    if (!order.isEmpty()) sql+=" ORDER BY "+order.join(", ");
    if (fetch>0) sql+=QString(" LIMIT %1 OFFSET %2").arg(fetch).arg(offset);
    return sql;
}

void iotdbNormalizeResult(const ConnectionProfile& profile, const TableDefinition& schema, QueryResult& result) {
    if (result.columns.size()!=schema.columns.size()) fail("IoTDB 查询投影与字段目录不一致");
    for (int index=0; index<schema.columns.size(); ++index) {
        auto resultName=result.columns[index];
        const auto& column=schema.columns[index];
        if (!profile.iotdbTable && !isTime(column) && resultName.startsWith("root."))
            resultName=design::unquote(measurementMatch(resultName).captured(1));
        if (resultName.compare(column.name,Qt::CaseInsensitive)!=0)
            fail("IoTDB 查询投影与字段目录不一致");
        result.columns[index]=column.name;
    }
}

bool iotdbCanWrite(const ConnectionProfile& profile, const TableDefinition& table) {
    return profile.driver==driver && !profile.readOnly && !profile.http.enabled && table.exists &&
        !isSystemCatalogNode(driver,table.node) &&
        table.node.kind==(profile.iotdbTable?"table":"iotdbDevice") &&
        std::count_if(table.columns.cbegin(),table.columns.cend(),isTime)==1 &&
        std::any_of(table.columns.cbegin(),table.columns.cend(),[](const auto& column) {
            return isField(column) && column.protectedReason.isEmpty();
        });
}

namespace {
QString dataKey(const ConnectionProfile& profile, const TableDefinition& schema, const QVector<QVariant>& row) {
    QStringList predicates;
    for (int index=0;index<schema.columns.size();++index) {
        const auto& column=schema.columns[index];
        if (!column.primaryKey) continue;
        const auto name=schemaColumnName(profile,column);
        if (absent(row[index])) {
            if (isTime(column)) fail("IoTDB 时间戳不能为空");
            predicates<<name+" IS NULL";
        } else predicates<<name+" = "+iotdbLiteral(row[index],column.type);
    }
    if (predicates.isEmpty()) fail("IoTDB 缺少记录定位字段");
    return predicates.join(" AND ");
}

bool sameValue(const QVariant& previous,const QVariant& current,const QString& type) {
    if (previous.userType()==QMetaType::QByteArray && current.userType()==QMetaType::QByteArray)
        return previous.toByteArray()==current.toByteArray();
    return iotdbLiteral(previous,type)==iotdbLiteral(current,type);
}

QString insertRow(const ConnectionProfile& profile, const TableDefinition& schema,
                  const DataRowChange& change, QStringList& removed, bool exporting=false) {
    QStringList columns,values;
    const auto target=iotdbObjectName(profile,schema.node);
    const bool adding=change.state==DataRowState::Inserted;
    bool hasField=false;
    for (int index=0;index<schema.columns.size();++index) {
        const auto& field=schema.columns[index];
        if ((!field.protectedReason.isEmpty() || (!field.primaryKey && !isField(field))) &&
            !(exporting && profile.iotdbTable && category(field)=="ATTRIBUTE")) {
            if (change.touched.contains(index)) fail("IoTDB 设备属性和逻辑测点不能在数据页修改");
            continue;
        }
        if (field.primaryKey && !adding && !sameValue(change.original[index],change.values[index],field.type))
            fail("IoTDB 设备标签和时间戳在写入后不可修改");
        if (!field.primaryKey && !adding && !change.touched.contains(index)) continue;
        const auto name=schemaColumnName(profile,field);
        if (isTime(field) && absent(change.values[index])) fail("IoTDB 时间戳不能为空");
        if (absent(change.values[index]) && !field.primaryKey) {
            if (adding) continue;
            if (profile.iotdbTable)
                fail("IoTDB 表模型跳过 INSERT 中的 NULL，无法单独清空已有值");
            removed<<target+'.'+name;
            continue;
        }
        if (field.type.compare("OBJECT",Qt::CaseInsensitive)==0)
            fail("IoTDB OBJECT 字段需要专用的对象写入接口");
        columns<<name;
        values<<iotdbLiteral(change.values[index],field.type);
        hasField|=isField(field);
    }
    if (!hasField && adding) fail("IoTDB 新增记录需要至少一个非空数据字段");
    if (!hasField) return {};
    return "INSERT INTO "+target+" ("+columns.join(", ")+')'+
        (!profile.iotdbTable && schema.node.tableProperties.value("iotdbAligned").toBool()?" ALIGNED":"")+
        " VALUES ("+values.join(", ")+')';
}
} // namespace

DataCommitResult writeIoTDbRows(Database& db, const ConnectionProfile& profile, const TableDefinition& baseline,
                               const QVector<DataRowChange>& changes, const Cancellation& cancel) {
    DataCommitResult out;
    bool wrote=false;
    try {
        if (changes.isEmpty()) return out;
        if (!iotdbCanWrite(profile,baseline) || changes.size()>1000) fail("请选择可编辑的 IoTDB 表或设备");
        const auto schema=readIoTDbTable(db,profile,baseline.node,cancel,false);
        if (schema.columns!=baseline.columns || schema.node.key!=baseline.node.key)
            fail("IoTDB 源对象结构已变化，请重新加载");
        const auto target=iotdbObjectName(profile,schema.node);
        struct Write { const DataRowChange* row; QString key; QStringList sql; };
        QVector<Write> writes;
        QSet<QString> keys;
        for (const auto& change:changes) {
            if (change.state==DataRowState::Clean) continue;
            const bool adding=change.state==DataRowState::Inserted;
            if (change.values.size()!=schema.columns.size() ||
                (!adding && change.original.size()!=schema.columns.size()) || !change.defaulted.isEmpty())
                fail("IoTDB 记录缺少必要字段或含有不支持的默认值");
            const auto key=dataKey(profile,schema,adding?change.values:change.original);
            if (keys.contains(key)) fail("同一时间戳和设备存在多项修改");
            keys.insert(key);
            QStringList sql;
            if (change.state==DataRowState::Deleted) {
                if (profile.iotdbTable) sql<<"DELETE FROM "+target+" WHERE "+key;
                else {
                    QStringList measurements;
                    for (const auto& column:schema.columns)
                        if (isField(column) && column.protectedReason.isEmpty())
                            measurements<<target+'.'+schemaColumnName(profile,column);
                    if (measurements.isEmpty()) fail("设备缺少可删除的物理测点");
                    sql<<"DELETE FROM "+measurements.join(", ")+" WHERE "+key;
                }
            } else {
                QStringList removed;
                const auto insert=insertRow(profile,schema,change,removed);
                if (!insert.isEmpty()) sql<<insert;
                if (!removed.isEmpty()) sql<<"DELETE FROM "+removed.join(", ")+" WHERE "+key;
            }
            if (!sql.isEmpty()) writes<<Write{&change,key,sql};
        }
        for (const auto& write:writes) {
            const auto state=write.row->state;
            auto current=read(db,iotdbSelect(profile,schema,write.key,{},2,0),cancel,2);
            requireComplete(current);
            iotdbNormalizeResult(profile,schema,current);
            if (state==DataRowState::Inserted) {
                if (!current.rows.isEmpty()) fail("IoTDB 此设备和时间戳已有记录，请重新加载");
            } else {
                if (current.rows.size()!=1) fail("IoTDB 原记录已变化，请重新加载");
                for (int index=0;index<schema.columns.size();++index)
                    if (!sameValue(write.row->original[index],current.rows[0][index],schema.columns[index].type))
                        fail("IoTDB 原记录已变化，请重新加载");
            }
            for (const auto& command:write.sql) {
                if (cancel->load()) fail("已停止 IoTDB 写入");
                const auto result=db.execute(command,{1},cancel);
                if (result.executionUnknown || result.cancelled) {
                    out.commitUnknown=true;
                    fail("IoTDB 写入的结果待确认，请重新加载");
                }
                if (!result.error.isEmpty()) fail(result.error);
                wrote=true;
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
            out.error+=QString("。已完整提交 %1 行，当前行部分写入时须刷新核对。")
                .arg(out.inserted+out.deleted+out.updated);
    }
    return out;
}

namespace {
QString columnType(const QString& value) {
    const auto type=value.trimmed().toUpper();
    static const QSet<QString> supported{"BOOLEAN","INT32","INT64","FLOAT","DOUBLE","TIMESTAMP",
        "DATE","TEXT","STRING","BLOB","OBJECT"};
    if (!supported.contains(type)) fail("请选择有效的 IoTDB 字段类型");
    return type;
}

QString columnDdl(const TableColumn& field) {
    const auto type=columnType(field.type);
    const auto use=category(field).isEmpty()?QString("FIELD"):category(field);
    if (!QStringList{"FIELD","ATTRIBUTE","TAG","TIME"}.contains(use))
        fail("请选择 TIME、TAG、ATTRIBUTE 或 FIELD");
    if ((use=="TAG" || use=="ATTRIBUTE") && type!="STRING")
        fail("IoTDB 的 TAG 和 ATTRIBUTE 字段使用 STRING");
    if (use=="TIME" && type!="TIMESTAMP") fail("IoTDB 时间列使用 TIMESTAMP");
    return identifier(field.name,true)+" "+type+" "+use+
        (field.comment.isEmpty()?QString{}:" COMMENT "+stringLiteral(field.comment));
}

QString sourceName(const ConnectionProfile& profile, const CatalogNode& node) {
    if (node.kind=="view") return iotdbObjectName(profile,node);
    if (node.kind=="trigger" || node.kind=="function") return identifier(node.object,profile.iotdbTable);
    fail("请选择 IoTDB 视图、触发器或函数");
}

QString sourceType(const QString& kind) {
    if (kind=="view") return "VIEW";
    if (kind=="trigger") return "TRIGGER";
    if (kind=="function") return "FUNCTION";
    fail("此 IoTDB 对象没有源代码操作");
}

bool word(const QVector<design::Token>& tokens, qsizetype index, const QString& heading) {
    return index<tokens.size() && tokens[index].kind==sql::TokenKind::Word &&
        tokens[index].text.compare(heading,Qt::CaseInsensitive)==0;
}

struct StatementTokens {
    QVector<design::Token> tokens;
    QByteArray text;
};

StatementTokens sourceTokens(const ConnectionProfile& profile,const QString& statement) {
    StatementTokens parsed;
    parsed.text=statement.trimmed().toUtf8();
    std::string error;
    const auto dialect=scriptDialect(driver,profile.iotdbTable);
    if (!sql::isSingleStatement({parsed.text.constData(),size_t(parsed.text.size())},dialect,error))
        fail("请输入一条完整的 IoTDB 语句");
    const auto lexed=sql::lex({parsed.text.constData(),size_t(parsed.text.size())},dialect);
    for (const auto& token:lexed.tokens) {
        const auto part=QString::fromUtf8(parsed.text.sliced(token.begin,token.end-token.begin));
        if (token.kind!=sql::TokenKind::Comment && part!=";")
            parsed.tokens<<design::Token{part,token.kind,int(token.begin),int(token.end)};
    }
    return parsed;
}
} // namespace

QString iotdbCopyTable(const TableDefinition& source, const CatalogNode& destination) {
    ConnectionProfile profile;
    profile.driver=driver;
    profile.iotdbTable=true;
    if (source.node.database!=destination.database ||
        source.node.object.compare(destination.object,Qt::CaseInsensitive)==0)
        fail("请选择同一个 IoTDB 数据库中的新表名");
    const auto parsed=sourceTokens(profile,source.rawSql);
    const auto& tokens=parsed.tokens;
    if (!word(tokens,0,"CREATE") || !word(tokens,1,"TABLE")) fail("IoTDB 未返回原始建表语句");
    const auto first=word(tokens,2,"IF") && word(tokens,3,"NOT") && word(tokens,4,"EXISTS") ? 5:2;
    auto next=first+1;
    QString name=design::unquote(tokens.value(first).text);
    if (tokens.value(next).text==".") {
        if (name.compare(source.node.database,Qt::CaseInsensitive)!=0) fail("IoTDB 表定义不在选定库");
        name=design::unquote(tokens.value(next+1).text);
        next+=2;
    }
    if (name.compare(source.node.object,Qt::CaseInsensitive)!=0 || tokens.value(next).text!="(")
        fail("IoTDB 原始建表语句和对象不一致");
    return "CREATE TABLE "+iotdbObjectName(profile,destination)+" "+QString::fromUtf8(parsed.text.mid(tokens[next].begin));
}

QStringList iotdbTableChanges(const TableDefinition& before, const TableDefinition& after) {
    ConnectionProfile profile;
    profile.driver=driver;
    profile.iotdbTable=true;
    if (after.node.kind!="table" || isSystemCatalogNode(driver,after.node) || !after.objects.isEmpty())
        fail("请选择 IoTDB 用户表");
    const auto target=iotdbObjectName(profile,after.node);
    QSet<QString> names;
    QStringList fields;
    for (const auto& field:after.columns) {
        const auto name=field.name.toCaseFolded();
        if (names.contains(name)) fail("IoTDB 字段名称重复");
        names.insert(name);
        fields<<columnDdl(field);
    }
    if (std::count_if(after.columns.cbegin(),after.columns.cend(),isTime)>1)
        fail("IoTDB 表只能有一个时间列");
    if (!before.exists) {
        if (fields.isEmpty()) fail("请至少定义一个 IoTDB 字段");
        return {"CREATE TABLE "+target+" ("+fields.join(", ")+')'+
            (after.comment.isEmpty()?QString{}:" COMMENT "+stringLiteral(after.comment))};
    }
    if (before.node.kind!="table" || before.node.object!=after.node.object || before.node.database!=after.node.database)
        fail("请使用重命名操作修改 IoTDB 表名");
    const auto ddl="ALTER TABLE "+target+' ';
    QStringList commands;
    for (const auto& previous:before.columns) {
        const auto field=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& item) {
            return item.originalName==previous.name;
        });
        const auto old=identifier(previous.name,true);
        if (field==after.columns.cend()) {
            if (isTime(previous) || isTag(previous)) fail("IoTDB 的时间列和设备标签不能直接删除");
            commands<<ddl+"DROP COLUMN "+old;
            continue;
        }
        if (category(*field)!=category(previous) || field->primaryKey!=previous.primaryKey)
            fail("IoTDB 字段类别写入后不可修改");
        if (isTime(previous) && field->name!=previous.name) fail("请保留 IoTDB 时间列名称");
        if (field->name!=previous.name) commands<<ddl+"RENAME COLUMN "+old+" TO "+identifier(field->name,true);
        if (field->type!=previous.type) {
            if (!isField(previous)) fail("只可修改 IoTDB 数据字段类型");
            commands<<ddl+"ALTER COLUMN "+identifier(field->name,true)+" SET DATA TYPE "+columnType(field->type);
        }
        if (field->comment!=previous.comment)
            commands<<"COMMENT ON COLUMN "+target+'.'+identifier(field->name,true)+" IS "+
                (field->comment.isEmpty()?QString("NULL"):stringLiteral(field->comment));
    }
    for (const auto& field:after.columns)
        if (field.originalName.isEmpty()) {
            if (isTime(field)) fail("已有 IoTDB 表不能添加时间列");
            commands<<ddl+"ADD COLUMN "+columnDdl(field);
        }
    if (before.comment!=after.comment)
        commands<<"COMMENT ON TABLE "+target+" IS "+(after.comment.isEmpty()?QString("NULL"):stringLiteral(after.comment));
    return commands;
}

QString iotdbSourceTemplate(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto target=sourceName(profile,node);
    if (node.kind=="view") return profile.iotdbTable ?
        "CREATE VIEW "+target+" (site TAG, reading DOUBLE FIELD) AS root.source.*;" :
        "CREATE VIEW "+target+" AS root.source.device.measurement;";
    if (node.kind=="function") return "CREATE FUNCTION "+target+
        " AS 'example.MeasurementFunction' USING URI 'file:///path/to/function.jar';";
    return "CREATE STATELESS TRIGGER "+target+" AFTER INSERT ON root.source.**\n"
        "AS 'example.MeasurementTrigger' USING URI 'file:///path/to/trigger.jar';";
}

QString iotdbSourceDrop(const ConnectionProfile& profile, const CatalogNode& node) {
    return "DROP "+sourceType(node.kind)+' '+sourceName(profile,node);
}

QString iotdbSourceCall(const ConnectionProfile& profile, const CatalogNode& node) {
    if (node.kind!="function") fail("仅可调用 IoTDB 函数");
    return "SELECT "+sourceName(profile,node)+"(reading) FROM "+
        (profile.iotdbTable?QString("source_table"):QString("root.source.device"))+" LIMIT 100;";
}

QString iotdbSourceStatement(const ConnectionProfile& profile, const CatalogNode& node,
                             const QString& statement, bool existing, bool rewriteTarget) {
    if (node.kind=="trigger" && profile.iotdbTable) fail("IoTDB 触发器由树模型管理");
    const auto parsed=sourceTokens(profile,statement);
    const auto& tokens=parsed.tokens;
    const auto type=sourceType(node.kind), name=sourceName(profile,node);
    const bool create=word(tokens,0,"CREATE"), alter=word(tokens,0,"ALTER");
    const bool start=word(tokens,0,"START"), stop=word(tokens,0,"STOP");
    qsizetype index=1;
    const bool replace=create && word(tokens,1,"OR") && word(tokens,2,"REPLACE");
    if (replace) index+=2;
    QString triggerMode;
    if (node.kind=="trigger" && create && (word(tokens,index,"STATEFUL") || word(tokens,index,"STATELESS")))
        triggerMode=tokens[index++].text.toUpper()+" ";
    if ((!existing && (!create || replace)) ||
        (existing && node.kind=="view" && !(alter || (create && profile.iotdbTable))) ||
        (existing && node.kind=="trigger" && !start && !stop) ||
        (existing && node.kind=="function") || !word(tokens,index++,type))
        fail("请选择当前对象支持的 IoTDB 语句");
    if (index>=tokens.size()) fail("缺少 IoTDB 对象名称");
    const auto begin=index++;
    while (index+1<tokens.size() && tokens[index].text==".") index+=2;
    QStringList targetParts;
    for (auto i=begin;i<index;i+=2) targetParts<<design::unquote(tokens[i].text);
    if (node.kind=="view" && !profile.iotdbTable) {
        const auto received=QString::fromUtf8(parsed.text.sliced(tokens[begin].begin,
            tokens[index-1].end-tokens[begin].begin));
        if ((!rewriteTarget && iotdbPath(received)!=name) || !name.startsWith(iotdbPath(node.database)+'.'))
            fail("IoTDB 视图路径和所选数据库不一致");
    } else {
        const auto requested=targetParts.takeLast();
        if ((!rewriteTarget && requested.compare(node.object,Qt::CaseInsensitive)!=0) ||
            (!targetParts.isEmpty() && (node.kind!="view" || targetParts.size()!=1 ||
                targetParts[0].compare(node.database,Qt::CaseInsensitive)!=0)))
            fail("IoTDB 语句目标和所选对象不一致");
    }
    if (start || stop) {
        if (index!=tokens.size()) fail("IoTDB 触发器启停只接受一个目标");
        return (start?QString("START TRIGGER "):QString("STOP TRIGGER "))+name;
    }
    if (index>=tokens.size()) fail("缺少 IoTDB 对象定义");
    const auto body=QString::fromUtf8(parsed.text.mid(tokens[index].begin));
    if (node.kind=="function" && !word(tokens,index,"AS")) fail("请输入 IoTDB UDF 的 Java 类");
    if (node.kind=="trigger" && !word(tokens,index,"AFTER") && !word(tokens,index,"BEFORE"))
        fail("请输入 IoTDB 触发事件");
    if (node.kind=="view" && !profile.iotdbTable && !word(tokens,index,"AS"))
        fail("请输入 IoTDB 逻辑视图的来源表达式");
    if (node.kind=="view" && alter && (word(tokens,index,"RENAME") || word(tokens,index,"IF")))
        fail("请通过目录操作修改 IoTDB 视图名称");
    return (alter?QString("ALTER "):existing?QString("CREATE OR REPLACE "):QString("CREATE "))+
        triggerMode+type+" "+name+" "+body;
}

SourceDefinition readIoTDbSource(Database& db, const ConnectionProfile& profile,
                                const CatalogNode& node, const Cancellation& cancel) {
    SourceDefinition source;
    source.node=node;
    const auto command=iotdbDefinitionSql(profile,node);
    if (profile.iotdbTable && node.kind=="view") source.sql=definitionText(db,command,cancel);
    else {
        const auto found=read(db,command,cancel);
        requireComplete(found);
        const auto row=std::find_if(found.rows.cbegin(),found.rows.cend(),[&](const auto& item) {
            return item.value(0).toString().compare(node.object,node.kind=="view"?Qt::CaseSensitive:Qt::CaseInsensitive)==0;
        });
        if (row==found.rows.cend()) fail("IoTDB 未找到所选对象");
        source.creationContext["iotdbSourceRow"]=QJsonValue::fromVariant(QVariant::fromValue(*row));
        if (node.kind=="view") {
            const auto sql=row->value(fieldIndex(found,"Source",6)).toString().trimmed();
            if (sql.isEmpty()) fail("IoTDB 未返回逻辑视图的来源表达式");
            source.sql="ALTER VIEW "+sourceName(profile,node)+" AS "+sql+";";
        } else if (node.kind=="trigger") {
            const auto state=row->value(3).toString();
            source.sql="-- 状态 "+state+"\n-- 路径 "+row->value(4).toString()+"\n-- Java 类 "+
                row->value(5).toString()+"\n"+
                (state.compare("ACTIVE",Qt::CaseInsensitive)==0?"STOP TRIGGER ":"START TRIGGER ")+sourceName(profile,node)+";";
        } else {
            source.creationContext["readOnlyDefinition"]=true;
            source.creationContext["readOnlyReason"]="Java 类的注册信息可查看。需在服务端部署新版本并重新注册。";
            source.sql="-- "+row->value(1).toString()+"\n-- Java 类 "+row->value(2).toString()+"\n"+
                iotdbSourceCall(profile,node);
        }
    }
    source.exists=true;
    return source;
}

SourceDesignResult applyIoTDbSource(const ConnectionProfile& profile, const SourceDefinition& before,
                                   const CatalogNode& node, const QString& sql, bool remove, const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    try {
        if (profile.readOnly || isSystemCatalogNode(driver,node)) fail("此 IoTDB 对象仅供查看");
        const auto statement=remove?iotdbSourceDrop(profile,node):iotdbSourceStatement(profile,node,sql,before.exists);
        auto target=profile;
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        if (before.exists) {
            const auto current=readIoTDbSource(*db,profile,before.node,cancel);
            if (current.sql!=before.sql || current.creationContext!=before.creationContext ||
                sourceName(profile,before.node)!=sourceName(profile,node))
                fail("IoTDB 对象已变化，请重新读取");
        }
        if (cancel->load()) { result.cancelled=true; return result; }
        const auto written=db->execute(statement,{1},cancel);
        if (written.executionUnknown || written.cancelled) {
            result.partial=true;
            fail("IoTDB 变更的执行结果待确认，请刷新目录");
        }
        if (!written.error.isEmpty()) fail(written.error);
        result.applied=true;
        result.deleted=remove;
        if (remove) result.definition.exists=false;
        else {
            try { result.definition=readIoTDbSource(*db,profile,node,cancel); }
            catch (const std::exception& error) { result.refreshError=QString::fromUtf8(error.what()); }
        }
    } catch (const std::exception& error) {
        result.cancelled=cancel->load();
        if (!result.cancelled || result.partial) result.error=QString::fromUtf8(error.what());
    }
    return result;
}

namespace {
void put(QIODevice& file, const QByteArray& data, const TaskContext& task) {
    if (task.cancel->load()) fail("已停止 IoTDB SQL 导出");
    if (file.write(data)!=data.size()) fail(file.errorString());
}

void putStatement(QIODevice& file, const QString& statement, const TaskContext& task) {
    auto sql=statement.trimmed();
    if (sql.isEmpty()) fail("IoTDB 未提供可重放的 SQL");
    if (!sql.endsWith(';')) sql+=';';
    put(file,sql.toUtf8()+"\n",task);
}

QString treeProperties(const QVariant& raw, const QString& type) {
    if (absent(raw) || raw.toString().isEmpty()) return {};
    QJsonParseError error;
    const auto object=QJsonDocument::fromJson(raw.toString().toUtf8(),&error);
    if (error.error!=QJsonParseError::NoError || !object.isObject())
        fail("IoTDB 返回的测点标签或属性无法无损导出");
    QStringList items;
    const auto props=object.object();
    for (auto item=props.constBegin();item!=props.constEnd();++item) {
        if (!item.value().isString()) fail("IoTDB 返回了未知的测点属性");
        items<<stringLiteral(item.key())+'='+stringLiteral(item.value().toString());
    }
    return items.isEmpty()?QString{}:" "+type+"("+items.join(", ")+")";
}

QString conventionName(const QString& value) {
    static const QRegularExpression token(R"(\A[A-Z0-9_]+\z)");
    if (!token.match(value).hasMatch()) fail("IoTDB 导出遇到未知的测点配置");
    return value;
}

void putTreeSchema(Database& db,QIODevice& file,const CatalogNode& node,const TaskContext& task) {
    const auto path=iotdbPath(node.object);
    const auto rows=read(db,"SHOW TIMESERIES "+path+".*",task.cancel);
    requireComplete(rows);
    QStringList definitions;
    for (const auto& row:rows.rows) {
        if (row.value(10).toString().contains("VIEW",Qt::CaseInsensitive)) continue;
        const auto series=iotdbPath(row.value(0).toString());
        const auto match=measurementMatch(series);
        if (series.left(match.capturedStart())!=path) fail("IoTDB 测点不在所选设备");
        const auto type=columnType(row.value(3).toString());
        const auto encoding=conventionName(row.value(4).toString());
        const auto compression=conventionName(row.value(5).toString());
        const auto alias=row.value(1).toString();
        const bool aligned=node.tableProperties.value("iotdbAligned").toBool();
        auto definition=aligned?match.captured(1):series;
        if (!alias.isEmpty()) definition+="("+identifier(alias,false)+")";
        definition+=" WITH DATATYPE="+type+" ENCODING="+encoding+" COMPRESSOR="+compression;
        if (!row.value(8).toString().isEmpty())
            fail("带有死区压缩配置的 IoTDB 测点需要使用服务端原生备份");
        definition+=treeProperties(row.value(6),"TAGS")+treeProperties(row.value(7),"ATTRIBUTES");
        if (aligned) definitions<<definition;
        else putStatement(file,"CREATE TIMESERIES "+definition,task);
    }
    if (!definitions.isEmpty())
        putStatement(file,"CREATE ALIGNED TIMESERIES "+path+" ("+definitions.join(", ")+")",task);
}

QVector<CatalogNode> fullDirectory(Database& db, const ConnectionProfile& profile, CatalogNode scope,
                                   const QString& kind, const Cancellation& cancel) {
    scope.kind=kind;
    const auto nodes=loadIoTDbCatalog(db,profile,scope,cancel);
    if (!nodes.error.isEmpty()) fail(nodes.error);
    if (nodes.cancelled || cancel->load()) fail("已停止 IoTDB SQL 导出");
    if (nodes.truncated) fail("IoTDB 目录超过导出上限");
    return nodes.nodes;
}

void putData(Database& db,QIODevice& file,const ConnectionProfile& profile,const CatalogNode& node,
             const TaskContext& task,qint64& written) {
    auto schema=readIoTDbTable(db,profile,node,task.cancel,false);
    schema.columns.erase(std::remove_if(schema.columns.begin(),schema.columns.end(),[](const auto& field) {
        return field.protectedReason=="逻辑视图测点";
    }),schema.columns.end());
    if (std::none_of(schema.columns.cbegin(),schema.columns.cend(),isField)) return;
    QStringList ordered;
    for (const auto& field:schema.columns)
        if (field.primaryKey) ordered<<schemaColumnName(profile,field);
    constexpr int pageSize=200;
    for (qint64 offset=0;;) {
        auto page=read(db,iotdbSelect(profile,schema,{},ordered,pageSize,offset),task.cancel,pageSize);
        requireComplete(page);
        iotdbNormalizeResult(profile,schema,page);
        for (const auto& row:page.rows) {
            DataRowChange change;
            change.state=DataRowState::Inserted;
            change.values=row;
            QStringList removed;
            const auto statement=insertRow(profile,schema,change,removed,true);
            putStatement(file,statement,task);
        }
        offset+=page.rows.size();
        written+=page.rows.size();
        if (task.report) task.report({written,0,TaskUnit::Rows,"正在导出 IoTDB 数据"});
        if (page.rows.size()<pageSize) break;
    }
}

QString treeDatabaseDdl(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto path=iotdbPath(node.database);
    const auto result=read(db,"SHOW DATABASES DETAILS "+path,cancel);
    requireComplete(result);
    const auto found=std::find_if(result.rows.cbegin(),result.rows.cend(),[&](const auto& row) {
        return row.value(0).toString()==path;
    });
    if (found==result.rows.cend()) fail("IoTDB 未找到导出的数据库");
    QString sql="CREATE DATABASE "+path;
    const auto interval=fieldIndex(result,"TimePartitionInterval");
    const auto spacing=fieldIndex(result,"Time Partition Interval",interval);
    if (spacing>=0 && found->value(spacing).toLongLong()>0)
        sql+=" WITH TIME_PARTITION_INTERVAL="+QString::number(found->value(spacing).toLongLong());
    return sql;
}
} // namespace

TaskResult exportIoTDbCachedSql(const QString& path,const ConnectionProfile& profile,const CatalogNode& target,
                               const QueryResult& result,const TableDefinition* definition,const TaskContext& task) {
    if (result.cellTruncated || result.columns.size()!=result.columnTypes.size())
        fail("IoTDB SQL 导出需要完整的缓存字段和类型");
    if (definition && definition->node.kind=="view") fail("请选择物理表或设备作为 SQL 写入目标");
    TableDefinition schema;
    schema.node=target;
    QSet<QString> names;
    for (int index=0;index<result.columns.size();++index) {
        auto name=result.columns[index];
        if (!profile.iotdbTable && name.startsWith("root."))
            name=design::unquote(measurementMatch(name).captured(1));
        if (name.isEmpty() || names.contains(name.toCaseFolded())) fail("IoTDB SQL 导出需要唯一字段名称");
        names.insert(name.toCaseFolded());
        TableColumn field;
        field.name=name;
        field.type=result.columnTypes[index];
        if (definition) {
            const auto original=std::find_if(definition->columns.cbegin(),definition->columns.cend(),[&](const auto& prior) {
                return prior.name==name;
            });
            if (original==definition->columns.cend()) fail("缓存列和 IoTDB 表字段不一致");
            field=*original;
        } else {
            field.attributes=name.compare("time",Qt::CaseInsensitive)==0?"TIME":"FIELD";
            if (isTime(field)) field.primaryKey=1;
        }
        schema.columns<<std::move(field);
    }
    if (std::none_of(schema.columns.cbegin(),schema.columns.cend(),isTime))
        fail("IoTDB SQL 导出需要时间戳字段，查询结果请将时间列命名为 time");
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    put(file,"-- Quesail IoTDB cached rows\n",task);
    qint64 written=0;
    for (const auto& values:result.rows) {
        if (values.size()!=schema.columns.size()) fail("IoTDB 缓存记录不完整");
        DataRowChange change;
        change.state=DataRowState::Inserted;
        change.values=values;
        QStringList removed;
        putStatement(file,insertRow(profile,schema,change,removed,true),task);
        ++written;
    }
    if (task.cancel->load() || !file.commit()) fail("无法完成 IoTDB SQL 导出");
    return {QString("已导出 %1 行 IoTDB 缓存数据").arg(written),{},{path}};
}

QString exportIoTDbSql(const ConnectionProfile& profile, const CatalogNode& scope,const QString& path,
                       const TaskContext& task,bool withData) {
    try {
        if (isSystemCatalogNode(driver,scope) ||
            (scope.kind!="database" && scope.kind!=(profile.iotdbTable?"table":"iotdbDevice")))
            fail("请选择 IoTDB 用户库、表或设备");
        auto target=profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        put(file,profile.iotdbTable?"-- Quesail IoTDB table model\n":"-- Quesail IoTDB tree model\n",task);
        if (withData) put(file,"-- Rows are paged from the source without a transactional snapshot.\n",task);
        auto relations=QVector<CatalogNode>{scope};
        if (scope.kind=="database") {
            putStatement(file,profile.iotdbTable?definitionText(*db,iotdbDefinitionSql(profile,scope),task.cancel):
                treeDatabaseDdl(*db,scope,task.cancel),task);
            relations=fullDirectory(*db,profile,scope,profile.iotdbTable?"tables":"iotdbDevices",task.cancel);
        }
        qint64 written=0;
        for (const auto& relation:relations) {
            if (profile.iotdbTable)
                putStatement(file,definitionText(*db,iotdbDefinitionSql(profile,relation),task.cancel),task);
            else putTreeSchema(*db,file,relation,task);
            if (withData) putData(*db,file,profile,relation,task,written);
        }
        if (scope.kind=="database")
            for (const auto& view:fullDirectory(*db,profile,scope,"views",task.cancel)) {
                if (profile.iotdbTable) putStatement(file,definitionText(*db,iotdbDefinitionSql(profile,view),task.cancel),task);
                else {
                    const auto source=readIoTDbSource(*db,profile,view,task.cancel);
                    putStatement(file,"CREATE "+source.sql.mid(QString("ALTER ").size()),task);
                }
            }
        if (task.cancel->load() || !file.commit()) fail("无法完成 IoTDB SQL 导出");
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

} // namespace quesail
