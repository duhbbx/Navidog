#include "dremio.hpp"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QtEndian>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto kind=DatabaseKind::Dremio;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
QueryResult read(Database& db, const QString& sql, const Cancellation& cancel, int rows=4096) {
    if (cancel->load()) fail("Dremio 查询已停止。");
    const auto result=db.execute(sql,{rows,8*1024*1024,1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("Dremio 查询已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}
int indexOf(const QStringList& fields, QStringView name) {
    const auto found=std::find_if(fields.cbegin(),fields.cend(),[&](const auto& field) {
        return QStringView(field).compare(name,Qt::CaseInsensitive)==0;
    });
    if (found==fields.cend()) fail("Dremio 元数据缺少字段："+name.toString());
    return int(found-fields.cbegin());
}
QString catalogSchema(const QString& name) {
    return name.startsWith('"') ? dremioPathParts(name).join('.') : name;
}

QHash<QString,QString> catalogPaths(Database& db,const Cancellation& cancel) {
    QHash<QString,QString> paths;
    QSet<QString> collisions;
    for (const auto& command : QStringList{
             "SELECT table_name,path FROM sys.\"tables\" LIMIT 10001",
             "SELECT view_name,path FROM sys.views LIMIT 10001"}) {
        const auto result=db.execute(command,{10000,8*1024*1024,16384},cancel);
        if (result.cancelled || cancel->load()) fail("Dremio 目录读取已停止。");
        if (!result.error.isEmpty() || result.truncated || result.cellTruncated) continue;
        for (const auto& row:result.rows) {
            const auto name=row.value(0).toString();
            const auto encoded=row.value(1).toString();
            if (name.isEmpty() || name.contains(',') || !encoded.startsWith('[') || !encoded.endsWith(']')) continue;
            auto parts=encoded.mid(1,encoded.size()-2).split(", ");
            if (parts.size()<2 || parts.contains(QString{}) || parts.takeLast()!=name) continue;
            const auto flat=parts.join('.');
            const auto qualified=dremioQualifiedPath(parts);
            if (paths.contains(flat) && paths.value(flat)!=qualified) collisions.insert(flat);
            else paths.insert(flat,qualified);
        }
    }
    for (const auto& collision:collisions) paths.remove(collision);
    return paths;
}
QString fieldSql(const TableColumn& column) {
    if (column.name.trimmed().isEmpty() || column.name.contains(QChar::Null) ||
        !dremioScalarType(column.type) || column.autoIncrement ||
        !column.defaultExpression.isEmpty() || !column.generatedExpression.isEmpty() ||
        !column.comment.isEmpty() || !column.collation.isEmpty() || !column.attributes.isEmpty())
        fail("通用设计器仅支持 Dremio 标量字段。其他字段选项请通过原生 SQL 管理。");
    return quoteIdentifier(column.name,kind)+" "+column.type+(column.nullable?"":" NOT NULL");
}
}

QStringList dremioPathParts(const QString& text) {
    if (text.isEmpty()) return {};
    QStringList parts;
    qsizetype offset=0;
    while (offset<text.size()) {
        QString part;
        if (text.at(offset)=='"') {
            bool closed=false;
            for (++offset; offset<text.size();) {
                const auto ch=text.at(offset++);
                if (ch!='"') { part+=ch; continue; }
                if (offset<text.size() && text.at(offset)=='"') { part+='"'; ++offset; continue; }
                closed=true;
                break;
            }
            if (!closed) fail("Dremio 路径的引号未闭合。");
        } else {
            const auto next=text.indexOf('.',offset);
            const auto end=next<0?text.size():next;
            part=text.mid(offset,end-offset);
            offset=end;
            if (part.contains('"')) fail("Dremio 路径中的标识符未正确引用。");
        }
        if (part.isEmpty() || part.contains(QChar::Null) || parts.size()>=64)
            fail("Dremio 路径无效。");
        parts<<part;
        if (offset==text.size()) break;
        if (text.at(offset++)!='.' || offset==text.size()) fail("Dremio 路径缺少名称。");
    }
    return parts;
}

QString dremioQualifiedPath(const QStringList& parts) {
    QStringList quoted;
    for (const auto& part:parts) {
        if (part.isEmpty() || part.contains(QChar::Null)) fail("Dremio 路径缺少名称。");
        quoted<<quoteIdentifier(part,kind);
    }
    return quoted.join('.');
}

QString dremioObjectName(const CatalogNode& node) {
    if (node.schema.contains('.') && !node.schema.startsWith('"'))
        fail("Dremio 目录未返回此路径的精确组件，请在查询中使用完整限定名。");
    auto parts=dremioPathParts(node.schema);
    if (!node.object.isEmpty()) parts<<node.object;
    return dremioQualifiedPath(parts);
}

QString dremioString(QString value) {
    if (value.contains(QChar::Null)) fail("Dremio 字符串含空字符。");
    return "'"+value.replace("'","''")+"'";
}

bool dremioScalarType(const QString& value) {
    static const QRegularExpression type(
        R"(\A(?:BOOLEAN|INT(?:EGER)?|BIGINT|FLOAT|DOUBLE(?: PRECISION)?|REAL|DECIMAL\s*\([0-9]{1,2}\s*,\s*[0-9]{1,2}\)|(?:VAR)?CHAR(?:ACTER VARYING)?(?:\([0-9]{1,7}\))?|VARBINARY(?:\([0-9]{1,7}\))?|DATE|TIME(?:STAMP)?(?:\([0-3]\))?)\z)",
        QRegularExpression::CaseInsensitiveOption);
    return type.match(value).hasMatch();
}

QString dremioScalarSql(const QVariant& value,const QString& type) {
    if (!dremioScalarType(type)) fail("此 Dremio 字段需要可精确表示的标量类型。");
    const auto cast=[&](const QString& text) { return "CAST("+text+" AS "+type+")"; };
    if (!value.isValid() || value.isNull()) return cast("NULL");
    if (type.startsWith("VARBINARY",Qt::CaseInsensitive)) {
        const auto bytes=value.userType()==QMetaType::QByteArray ? value.toByteArray().toHex() : value.toString().toLatin1();
        static const QRegularExpression hex(R"(\A(?:[0-9a-fA-F]{2})*\z)");
        if (!hex.match(QString::fromLatin1(bytes)).hasMatch()) fail("请输入有效的二进制十六进制。");
        return cast("X'"+QString::fromLatin1(bytes)+"'");
    }
    auto text=value.toString();
    if (value.userType()==QMetaType::QDateTime)
        text=value.toDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz");
    if (value.userType()==QMetaType::QDate) text=value.toDate().toString(Qt::ISODate);
    if (value.userType()==QMetaType::QTime) text=value.toTime().toString(Qt::ISODateWithMs);
    return cast(dremioString(text));
}

namespace {
std::optional<QueryResult> dremioTableProperties(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    if (node.kind!="table" || node.schema.isEmpty() || isSystemCatalogNode(kind,node)) return {};
    auto result=db.execute("SHOW TBLPROPERTIES "+dremioObjectName(node),{1024,4*1024*1024,65536},cancel);
    if (result.cancelled || cancel->load()) fail("Dremio 查询已停止。");
    if (!result.error.isEmpty() || result.truncated || result.cellTruncated ||
        !result.columns.contains("table_property_name",Qt::CaseInsensitive) ||
        !result.columns.contains("table_property_value",Qt::CaseInsensitive)) return {};
    return result;
}

// The dremio.primary_key value is a JSON string containing a Base64 Arrow
// Schema FlatBuffer. Only Schema.fields and Field.name are needed here.
QStringList dremioPrimaryFields(const QString& property) {
    const auto encoded=property.trimmed();
    if (encoded.size()>65536 || !encoded.startsWith('"') || !encoded.endsWith('"'))
        fail("Dremio 主键元数据格式无效。");
    const auto array=QJsonDocument::fromJson("["+encoded.toUtf8()+"]").array();
    if (array.size()!=1 || !array.first().isString()) fail("Dremio 主键元数据格式无效。");
    const auto value=array.first().toString();
    const auto decoded=QByteArray::fromBase64Encoding(value.toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=value)
        fail("Dremio 主键元数据的 Base64 无效。");
    const auto& bytes=decoded.decoded;
    const auto available=[&](qint64 pos,qint64 size) {
        if (pos<0 || size<0 || pos>bytes.size() || size>bytes.size()-pos)
            fail("Dremio 主键元数据超出边界。");
    };
    const auto word=[&](qint64 pos) {
        available(pos,4);
        return qFromLittleEndian<quint32>(bytes.constData()+pos);
    };
    const auto half=[&](qint64 pos) {
        available(pos,2);
        return qFromLittleEndian<quint16>(bytes.constData()+pos);
    };
    const auto follow=[&](qint64 pos) {
        const auto offset=word(pos);
        if (offset<4) fail("Dremio 主键元数据的引用无效。");
        const auto destination=pos+offset;
        available(destination,4);
        return destination;
    };
    const auto tableField=[&](qint64 table,int slot) -> std::optional<qint64> {
        available(table,4);
        const auto vtable=table-qFromLittleEndian<qint32>(bytes.constData()+table);
        const auto length=half(vtable), object=half(vtable+2);
        available(vtable,length);
        available(table,object);
        if (length<4 || length%2 || object<4) fail("Dremio 主键元数据的表结构无效。");
        const auto entry=4+slot*2;
        if (entry+2>length) return {};
        const auto offset=half(vtable+entry);
        if (offset==0) return {};
        if (offset<4 || offset+4>object) fail("Dremio 主键元数据的字段引用无效。");
        return follow(table+offset);
    };
    const auto vector=tableField(follow(0),1);
    if (!vector) return {};
    const auto count=word(*vector);
    if (count>512) fail("Dremio 主键字段超过读取上限。");
    available(*vector+4,qint64(count)*4);
    QStringList fields;
    QSet<QString> seen;
    for (quint32 i=0;i<count;++i) {
        const auto field=tableField(follow(*vector+4+qint64(i)*4),0);
        if (!field) fail("Dremio 主键字段缺少名称。");
        const auto length=word(*field);
        if (length<1 || length>4096) fail("Dremio 主键字段名称无效。");
        available(*field+4,qint64(length)+1);
        const auto text=bytes.mid(*field+4,length);
        const auto name=QString::fromUtf8(text);
        const auto folded=name.toCaseFolded();
        if (bytes.at(*field+4+length)!=0 || name.toUtf8()!=text || name.contains(QChar::Null) || seen.contains(folded))
            fail("Dremio 主键字段名称重复或格式无效。");
        fields<<name;
        seen.insert(folded);
    }
    return fields;
}
}

bool dremioIcebergTable(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    return dremioTableProperties(db,node,cancel).has_value();
}

QString dremioIcebergSnapshot(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto history=db.execute("SELECT snapshot_id FROM TABLE(table_history("+
        dremioString(dremioObjectName(node))+")) WHERE is_current_ancestor ORDER BY made_current_at DESC LIMIT 1",
        {1,4096,1024},cancel);
    if (history.cancelled || cancel->load()) fail("Dremio 查询已停止。");
    if (!history.error.isEmpty() || history.truncated || history.cellTruncated) return {};
    return history.rows.value(0).value(0).toString();
}

CatalogResult loadDremioCatalog(Database& db, const CatalogNode& parent, const Cancellation& cancel) {
    CatalogResult out;
    const auto add=[&](const QString& type,const QString& name,bool expandable=true) -> CatalogNode& {
        auto node=parent;
        node.kind=type;
        node.name=name;
        node.expandable=expandable;
        node.key.clear();
        node.comment.clear();
        node.detail.clear();
        node.tableProperties.clear();
        out.nodes<<node;
        return out.nodes.last();
    };
    try {
        if (parent.kind=="connection") {
            const auto result=read(db,"SELECT SCHEMA_NAME FROM INFORMATION_SCHEMA.SCHEMATA ORDER BY SCHEMA_NAME",cancel,10000);
            out.truncated=result.truncated || result.cellTruncated;
            const bool needsPath=std::any_of(result.rows.cbegin(),result.rows.cend(),[](const auto& row) {
                return row.value(0).toString().contains('.');
            });
            // INFORMATION_SCHEMA flattens paths. The administration views can
            // recover dots that belong to a single folder name.
            const auto paths=needsPath ? catalogPaths(db,cancel) : QHash<QString,QString>{};
            for (const auto& row:result.rows) {
                const auto schema=row.value(0).toString();
                if (schema.isEmpty()) continue;
                auto& node=add("schema",schema);
                node.schema=paths.value(schema,schema);
                node.database.clear();
                node.object.clear();
            }
        } else if (parent.kind=="schema") {
            add("tables","表");
            add("views","视图");
            if (!isSystemCatalogNode(kind,parent)) add("functions","函数");
        } else if (parent.kind=="tables" || parent.kind=="views") {
            const auto table=parent.kind=="tables";
            const auto result=read(db,"SELECT TABLE_NAME,TABLE_TYPE FROM INFORMATION_SCHEMA.\"TABLES\" WHERE TABLE_SCHEMA="+
                dremioString(catalogSchema(parent.schema))+" ORDER BY TABLE_NAME",cancel,10000);
            out.truncated=result.truncated || result.cellTruncated;
            for (const auto& row:result.rows) {
                const auto name=row.value(0).toString(), type=row.value(1).toString();
                if (name.isEmpty() || (table ? !QStringList{"TABLE","BASE TABLE","SYSTEM_TABLE"}.contains(type) : type!="VIEW"))
                    continue;
                auto& node=add(table?"table":"view",name);
                node.object=name;
                node.detail=type;
            }
        } else if (parent.kind=="table" || parent.kind=="view") {
            add("columns","字段");
            if (parent.kind=="table" && !isSystemCatalogNode(kind,parent))
                add("primaryKeys","主键");
        } else if (parent.kind=="primaryKeys") {
            auto relation=parent;
            relation.kind="table";
            const auto table=readDremioTable(db,relation,cancel,true);
            if (!table.node.tableProperties.value("dremioPrimaryKnown").toBool())
                fail("当前数据集未公开 Dremio Iceberg 主键属性。");
            const auto primary=table.node.tableProperties.value("dremioPrimaryFields").toStringList();
            if (!primary.isEmpty())
                add("primaryKey","PRIMARY KEY",false).detail=primary.join(", ");
        } else if (parent.kind=="columns") {
            const auto definition=readDremioTable(db,parent,cancel,false);
            for (const auto& field:definition.columns)
                add("column",field.name,false).detail=field.type;
        } else if (parent.kind=="functions") {
            const auto result=read(db,"SELECT name,createdAt FROM sys.user_defined_functions ORDER BY name",cancel,10000);
            out.truncated=result.truncated || result.cellTruncated;
            if (parent.schema.contains('.') && !parent.schema.startsWith('"')) return out;
            const auto scope=dremioPathParts(parent.schema);
            for (const auto& row:result.rows) {
                auto path=dremioPathParts(row.value(0).toString());
                if (path.isEmpty()) continue;
                const auto function=path.takeLast();
                if (path!=scope) continue;
                auto& node=add("function",function,false);
                node.object=function;
                node.key=row.value(1).toString();
            }
        }
    } catch (const std::exception& error) {
        out.nodes.clear();
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(error.what());
    }
    return out;
}

TableDefinition readDremioTable(Database& db,const CatalogNode& node,const Cancellation& cancel,bool details) {
    if (node.schema.isEmpty() || node.object.isEmpty()) fail("请选择 Dremio 数据集。");
    const auto name=dremioObjectName(node);
    const auto result=read(db,"DESCRIBE TABLE "+name,cancel);
    if (result.truncated || result.cellTruncated || result.rows.isEmpty()) fail("未完整读取 Dremio 数据集字段。");
    const auto colName=indexOf(result.columns,u"COLUMN_NAME");
    const auto type=indexOf(result.columns,u"DATA_TYPE");
    const auto nullable=indexOf(result.columns,u"IS_NULLABLE");
    const auto precision=indexOf(result.columns,u"NUMERIC_PRECISION");
    const auto scale=indexOf(result.columns,u"NUMERIC_SCALE");
    TableDefinition definition;
    definition.node=node;
    definition.exists=true;
    definition.detailsLoaded=details;
    for (const auto& row:result.rows) {
        TableColumn column;
        column.name=column.originalName=row.value(colName).toString();
        column.type=row.value(type).toString();
        column.nullable=!QStringList{"NO","FALSE","0"}.contains(row.value(nullable).toString().toUpper());
        if (column.type.compare("DECIMAL",Qt::CaseInsensitive)==0)
            column.type=QString("DECIMAL(%1,%2)").arg(row.value(precision).toInt()).arg(row.value(scale).toInt());
        if (column.name.isEmpty() || column.type.isEmpty()) fail("Dremio 数据集字段缺少名称或类型。");
        definition.columns<<column;
    }
    if (details) {
        if (node.kind=="view") {
            const auto ddl=read(db,"SHOW CREATE VIEW "+name,cancel,2);
            if (ddl.rows.size()!=1 || ddl.truncated || ddl.cellTruncated) fail("未完整读取 Dremio 视图定义。");
            definition.rawSql=ddl.rows.front().value(indexOf(ddl.columns,u"sql_definition")).toString();
        } else if (node.kind=="table") {
            if (const auto metadata=dremioTableProperties(db,node,cancel)) {
                const auto propertyName=indexOf(metadata->columns,u"TABLE_PROPERTY_NAME");
                const auto propertyValue=indexOf(metadata->columns,u"TABLE_PROPERTY_VALUE");
                std::optional<QStringList> primary;
                for (const auto& property:metadata->rows) {
                    if (property.value(propertyName).toString()!="dremio.primary_key") continue;
                    if (primary) fail("Dremio 返回了重复的主键属性。");
                    primary=dremioPrimaryFields(property.value(propertyValue).toString());
                }
                QStringList fields;
                for (const auto& id:primary.value_or(QStringList{})) {
                    auto field=std::find_if(definition.columns.begin(),definition.columns.end(),[&](const auto& candidate) {
                        return candidate.name.compare(id,Qt::CaseInsensitive)==0;
                    });
                    if (field==definition.columns.end() ||
                        std::count_if(definition.columns.cbegin(),definition.columns.cend(),[&](const auto& candidate) {
                            return candidate.name.compare(id,Qt::CaseInsensitive)==0;
                        })!=1)
                        fail("Dremio 主键与数据集字段不匹配，请重新读取。");
                    fields<<field->name;
                    field->primaryKey=fields.size();
                }
                definition.node.tableProperties["dremioPrimaryKnown"]=true;
                definition.node.tableProperties["dremioPrimaryFields"]=fields;
            }
            // SHOW CREATE TABLE is limited to Nessie. A DESCRIBE result still
            // permits read-only inspection of other sources.
            const auto ddl=db.execute("SHOW CREATE TABLE "+name,{2,2*1024*1024,1024*1024},cancel);
            if (ddl.cancelled || cancel->load()) fail("Dremio 查询已停止。");
            if (ddl.error.isEmpty() && !ddl.truncated && !ddl.cellTruncated && ddl.rows.size()==1)
                definition.rawSql=ddl.rows.front().value(indexOf(ddl.columns,u"sql_definition")).toString();
        }
    }
    return definition;
}

QStringList dremioTableChanges(const TableDefinition& before,const TableDefinition& after) {
    const auto& node=after.node;
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() ||
        isSystemCatalogNode(kind,node) || after.columns.isEmpty() || !after.objects.isEmpty() ||
        !after.primaryKeyName.isEmpty() || !after.engine.isEmpty() || !after.charset.isEmpty() ||
        !after.collation.isEmpty() || !after.tablespace.isEmpty() || !after.rowFormat.isEmpty() ||
        !after.comment.isEmpty() || after.withoutRowid)
        fail("请选择 Dremio 用户表并填写字段。");
    const auto name=dremioObjectName(node);
    const auto alter="ALTER TABLE "+name+" ";
    QStringList columns,statements,kept,expected;
    QMap<int,QString> primary;
    QSet<QString> unique,original;
    if (before.exists && (before.node.schema!=node.schema || before.node.object!=node.object))
        fail("表身份已变化，请刷新。");
    for (const auto& column:after.columns) {
        const auto folded=column.name.toCaseFolded();
        if (unique.contains(folded)) fail("Dremio 字段名称重复。");
        unique.insert(folded);
        if (column.primaryKey) {
            if (column.primaryKey<1 || primary.contains(column.primaryKey))
                fail("Dremio 主键字段顺序无效。");
            primary.insert(column.primaryKey,column.name);
        }
        if (!before.exists) { columns<<fieldSql(column); continue; }
        if (column.originalName.isEmpty()) {
            if (!column.nullable) fail("Dremio 不能为已有表增加 NOT NULL 字段。");
            statements<<alter+"ADD COLUMNS ("+fieldSql(column)+")";
            continue;
        }
        const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& entry) {
            return entry.name==column.originalName;
        });
        if (old==before.columns.cend() || original.contains(old->name)) fail("字段来源已变化，请刷新。");
        original.insert(old->name);
        kept<<old->name;
        auto field=column;
        field.primaryKey=old->primaryKey;
        if (field!=*old) {
            field.nullable=true;
            statements<<alter+"CHANGE COLUMN "+quoteIdentifier(old->name,kind)+" "+fieldSql(field)+
                (column.nullable!=old->nullable ? (column.nullable ? " DROP NOT NULL" : " NOT NULL") : "");
        }
    }
    if (!before.exists) {
        if (!primary.isEmpty()) fail("请先创建 Iceberg 表，再设置主键。");
        return {"CREATE TABLE "+name+" ("+columns.join(", ")+")"};
    }
    for (const auto& old:before.columns) {
        if (original.contains(old.name)) expected<<old.name;
        else statements<<alter+"DROP COLUMN "+quoteIdentifier(old.name,kind);
    }
    if (kept!=expected) fail("Dremio 不支持在此处调整已有字段顺序。");
    const QStringList newPrimary(primary.values());
    const auto oldPrimary=before.node.tableProperties.value("dremioPrimaryFields").toStringList();
    if (newPrimary!=oldPrimary) {
        if (!before.node.tableProperties.value("dremioPrimaryKnown").toBool())
            fail("Dremio 主键属性未完整读取，请刷新表结构。");
        if (!statements.isEmpty())
            fail("请将 Dremio 主键和字段变更分开保存。");
        for (int i=1;i<=primary.size();++i)
            if (!primary.contains(i)) fail("Dremio 主键字段顺序必须连续。");
        statements<<alter+(newPrimary.isEmpty()?QString("DROP PRIMARY KEY"):
            "ADD PRIMARY KEY ("+formatIdentifierList(newPrimary,kind)+")");
    }
    if (statements.size()>1) fail("Dremio DDL 独立提交，请每次保存一项变更。");
    return statements;
}

SourceDefinition readDremioFunction(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=read(db,"DESCRIBE FUNCTION "+dremioObjectName(node),cancel,2);
    if (result.rows.size()!=1 || result.truncated || result.cellTruncated) fail("未完整读取 Dremio 函数。");
    const auto& row=result.rows.front();
    const auto argumentText=row.value(indexOf(result.columns,u"Input")).toString().trimmed();
    const auto returns=row.value(indexOf(result.columns,u"Returns")).toString().trimmed();
    const auto body=row.value(indexOf(result.columns,u"Body")).toString().trimmed();
    if (returns.isEmpty() || body.isEmpty()) fail("Dremio 未返回完整函数定义。");
    SourceDefinition out;
    out.exists=true;
    out.node=node;
    out.creationContext["dremioReturnType"]=returns;
    out.creationContext["dremioInput"]=argumentText;
    out.creationContext["dremioOwner"]=row.value(indexOf(result.columns,u"Owner")).toString();
    QStringList arguments;
    static const QRegularExpression argument(R"(\A("(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)\s+(.+)\z)");
    for (const auto& entry:argumentText.split('\n',Qt::SkipEmptyParts)) {
        const auto value=entry.trimmed();
        const auto match=argument.match(value);
        if (!match.hasMatch()) fail("无法读取 Dremio 函数的完整参数签名。");
        auto parameter=node;
        parameter.kind="parameter";
        parameter.name=dremioPathParts(match.captured(1)).front();
        parameter.detail="IN "+match.captured(2);
        out.parameters<<parameter;
        arguments<<quoteIdentifier(parameter.name,kind)+" "+match.captured(2);
    }
    out.sql="CREATE FUNCTION "+dremioObjectName(node)+"("+arguments.join(", ")+") RETURNS "+returns+" RETURN "+body;
    return out;
}

QString dremioFunctionCall(const SourceDefinition& definition,const QStringList& arguments) {
    const auto call=dremioObjectName(definition.node)+"("+arguments.join(", ")+")";
    if (definition.creationContext.value("dremioReturnType").toString().startsWith("TABLE",Qt::CaseInsensitive))
        return "SELECT * FROM TABLE("+call+")";
    return "SELECT "+call+" AS result";
}
MetadataSnapshot collectDremioMetadata(Database& db,const ConnectionProfile& p,const QString& schema,
                                       const Cancellation& cancel,bool fields,bool definitions) {
    MetadataSnapshot out;
    out.driver=p.driver;
    out.profileId=p.id;
    out.identity=metadataIdentity(p);
    out.schema=schema;
    out.key=metadataKey(p,{},schema);
    out.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    out.serverVersion=db.serverVersion();
    out.verified=out.tablesComplete=out.routinesComplete=true;
    out.columnsComplete=fields;
    out.commentsRead=out.commentsComplete=out.definitionsRead=out.definitionsComplete=true;
    for (const auto& group:QStringList{"tables","views","functions"}) {
      CatalogNode folder;
      folder.kind=group;
      folder.schema=schema;
      const auto objects=loadDremioCatalog(db,folder,cancel);
      if (objects.cancelled || cancel->load()) throw std::runtime_error("Dremio 目录读取已停止。");
      if (!objects.error.isEmpty() || objects.truncated) {
        if (group=="functions") out.routinesComplete=false;
        else out.tablesComplete=false;
        out.objectWarning=objects.error.left(512);
      }
      for (const auto& node:objects.nodes) {
        MetadataObject record;
        record.kind=node.kind;
        record.schema=schema;
        record.name=node.object;
        record.type=node.detail;
        record.key=QString::fromLatin1(QCryptographicHash::hash((node.kind+QChar(31)+schema+QChar(31)+node.object).toUtf8(),QCryptographicHash::Sha256).toHex());
        try {
          if (node.kind=="function") {
            if (definitions) record.definition=readDremioFunction(db,node,cancel).sql;
          } else if (fields) {
            const auto definition=readDremioTable(db,node,cancel,false);
            for (const auto& field:definition.columns) {
              MetadataColumn column;
              column.name=field.name;
              column.type=field.type;
              column.nonNullKnown=!field.nullable;
              column.ordinal=int(record.columns.size());
              record.columns<<column;
            }
          }
        } catch (const std::exception&) {
          if (cancel->load()) throw;
          if (node.kind=="function") out.definitionsComplete=false;
          else out.columnsComplete=false;
        }
        out.objects<<record;
      }
    }
    return out;
}

}
