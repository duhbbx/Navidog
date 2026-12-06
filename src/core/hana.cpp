#include "navidog/hana.hpp"

#include "jdbc_catalog.hpp"
#include "navidog/sequence_design.hpp"
#include "navidog/source_design.hpp"

#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace navidog {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
QueryResult complete(QueryResult result,const Cancellation& cancel) {
    if (result.cancelled || cancel->load()) fail("SAP HANA 目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("SAP HANA 目录超过完整读取上限。");
    return result;
}
QueryResult read(Database& db,const QString& sql,const QVector<QVariant>& bindings,const Cancellation& cancel) {
    return complete(db.executeBound(sql,bindings,{6000,16*1024*1024,1048576},cancel),cancel);
}
QVariant field(const QueryResult& data,const QVector<QVariant>& row,const QString& name) {
    for (int index=0;index<data.columns.size();++index)
        if (data.columns[index].compare(name,Qt::CaseInsensitive)==0) return row.value(index);
    return {};
}
QString dbRule(int value) {
    const QStringList rules{"CASCADE","RESTRICT","SET NULL","NO ACTION","SET DEFAULT"};
    return rules.value(value,"NO ACTION");
}
QVector<QVariant> scope(const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty()) fail("请选择完整的 SAP HANA Schema 和对象。");
    return {node.schema,node.object};
}
}

QString hanaTableIdentity(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    if (node.kind!="table" || isSystemCatalogNode(K::SapHana,node)) return {};
    const auto rows=read(db,"SELECT TABLE_OID FROM SYS.TABLES WHERE SCHEMA_NAME=? AND TABLE_NAME=? "
                            "AND IS_TEMPORARY='FALSE' AND TABLE_TYPE IN ('ROW','COLUMN')",scope(node),cancel);
    return rows.rows.size()==1 ? rows.rows.front().value(0).toString() : QString{};
}

bool hanaScalarColumn(const TableColumn& column) {
    return QStringList{"TINYINT","SMALLINT","INTEGER","INT","BIGINT","DECIMAL","SMALLDECIMAL",
        "REAL","DOUBLE","FLOAT","BOOLEAN","CHAR","NCHAR","VARCHAR","NVARCHAR","ALPHANUM","SHORTTEXT",
        "DATE","TIME","SECONDDATE","TIMESTAMP","BINARY","VARBINARY"}.contains(column.type.section('(',0,0).toUpper());
}

QString hanaValueSql(const QVariant& value,const QString& type) {
    if (value.isNull()) return "NULL";
    auto base=type.section('(',0,0).trimmed().toUpper();
    if (base=="VARBINARY" || base=="BINARY" || base=="BLOB" || value.userType()==QMetaType::QByteArray) {
        if (value.userType()!=QMetaType::QByteArray) fail("SAP HANA 二进制字段没有返回原始字节。");
        return "HEXTOBIN('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    }
    const auto text=value.toString();
    if (text.contains(QChar(0))) fail("SAP HANA 导出值含空字符。");
    if (base=="BOOLEAN") {
        if (text.compare("true",Qt::CaseInsensitive)==0 || text=="1") return "TRUE";
        if (text.compare("false",Qt::CaseInsensitive)==0 || text=="0") return "FALSE";
        fail("SAP HANA 布尔值不可重放。");
    }
    if (QStringList{"TINYINT","SMALLINT","INTEGER","INT","BIGINT","DECIMAL","SMALLDECIMAL","REAL","DOUBLE","FLOAT"}.contains(base)) {
        static const QRegularExpression valid(R"(\A[+-]?\d+(?:\.\d*)?(?:[Ee][+-]?\d+)?\z)");
        if (!valid.match(text).hasMatch()) fail("SAP HANA 数值不可重放。");
        return text;
    }
    auto escaped=text;
    escaped.replace("'", "''");
    const auto string="'"+escaped+"'";
    if (QStringList{"DATE","TIME","SECONDDATE","TIMESTAMP"}.contains(base))
        return "CAST("+string+" AS "+base+")";
    return string;
}

TableDefinition readHanaTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                             const Cancellation& cancel,bool details) {
    auto selected=node;
    if (selected.schema.isEmpty())
        selected.schema=read(db,"SELECT CURRENT_SCHEMA FROM DUMMY",{},cancel).rows.value(0).value(0).toString();
    const auto bindings=scope(selected);
    auto table=readJdbcTable(db,selected,cancel,selected.kind=="table");
    table.node.database=profile.database;
    table.detailsLoaded=details;
    if (node.kind!="table") return table;
    table.node.key=hanaTableIdentity(db,selected,cancel);
    for (const auto& row : read(db,"SELECT COLUMN_NAME,GENERATION_TYPE FROM SYS.TABLE_COLUMNS WHERE SCHEMA_NAME=? "
                                  "AND TABLE_NAME=? AND GENERATION_TYPE IS NOT NULL",bindings,cancel).rows)
        for (auto& field : table.columns) {
            if (field.name!=row.value(0).toString() || row.value(1).toString().isEmpty()) continue;
            field.protectedReason="SAP HANA 已有标识或系统生成字段通过原生 SQL 管理。";
            field.generation=row.value(1).toString();
        }
    if (!details) return table;
    const auto info=read(db,"SELECT TABLE_TYPE,COMMENTS FROM SYS.TABLES WHERE SCHEMA_NAME=? AND TABLE_NAME=?",bindings,cancel);
    table.engine=info.rows.value(0).value(0).toString();
    table.comment=info.rows.value(0).value(1).toString();
    const auto constraints=read(db,"SELECT CONSTRAINT_NAME,COLUMN_NAME,IS_PRIMARY_KEY,IS_UNIQUE_KEY,CHECK_CONDITION "
                                   "FROM SYS.CONSTRAINTS WHERE SCHEMA_NAME=? AND TABLE_NAME=? ORDER BY CONSTRAINT_NAME,POSITION",
                                   bindings,cancel);
    QMap<QString,TableObject> objects;
    for (const auto& row : constraints.rows) {
        const auto name=row.value(0).toString();
        if (name.isEmpty() || row.value(2).toString()=="TRUE") continue;
        if (row.value(3).toString()!="TRUE" && row.value(4).toString().isEmpty()) continue;
        auto& object=objects[name];
        object.name=object.originalName=name;
        if (row.value(3).toString()=="TRUE") {
            object.kind=TableObjectKind::Index;
            object.unique=object.constraint=true;
            object.columns<<row.value(1).toString();
            object.expression=formatIdentifierList(object.columns,K::SapHana);
        } else {
            object.kind=TableObjectKind::Check;
            object.expression=row.value(4).toString();
        }
    }
    const auto foreign=complete(db.jdbcMetadata(JdbcMetadata::ImportedKeys,selected.schema,selected.object,
                                                {4000,8*1024*1024,4096},cancel),cancel);
    for (const auto& row : foreign.rows) {
        const auto name=field(foreign,row,"FK_NAME").toString();
        if (name.isEmpty()) fail("SAP HANA 外键名称缺失。");
        auto& object=objects[name];
        object.kind=TableObjectKind::ForeignKey;
        object.name=object.originalName=name;
        object.columns<<field(foreign,row,"FKCOLUMN_NAME").toString();
        object.referenceColumns<<field(foreign,row,"PKCOLUMN_NAME").toString();
        object.referenceTable=field(foreign,row,"PKTABLE_NAME").toString();
        object.referenceSchema=field(foreign,row,"PKTABLE_SCHEM").toString();
        object.onDelete=dbRule(field(foreign,row,"DELETE_RULE").toInt());
        object.onUpdate=dbRule(field(foreign,row,"UPDATE_RULE").toInt());
        const auto timing=field(foreign,row,"DEFERRABILITY").toInt();
        object.deferrable=timing==5 || timing==6;
        object.initiallyDeferred=timing==5;
    }
    QHash<QString,QString> methods;
    for (const auto& row : read(db,"SELECT INDEX_NAME,INDEX_TYPE FROM SYS.INDEXES WHERE SCHEMA_NAME=? AND TABLE_NAME=?",
                                bindings,cancel).rows)
        methods.insert(row.value(0).toString(),row.value(1).toString());
    const auto indexes=complete(db.jdbcMetadata(JdbcMetadata::Indexes,selected.schema,selected.object,
                                                 {4000,8*1024*1024,4096},cancel),cancel);
    for (const auto& row : indexes.rows) {
        const auto name=field(indexes,row,"INDEX_NAME").toString();
        const auto column=field(indexes,row,"COLUMN_NAME").toString();
        if (name.isEmpty() || column.isEmpty() || name==table.primaryKeyName ||
            (objects.contains(name) && objects[name].constraint))
            continue;
        auto& object=objects[name];
        object.kind=TableObjectKind::Index;
        object.name=object.originalName=name;
        object.unique=!field(indexes,row,"NON_UNIQUE").toBool();
        object.columns<<column;
        object.expression=formatIdentifierList(object.columns,K::SapHana);
        object.method=methods.value(name);
        if (!QStringList{"","BTREE","BTREE_UNIQUE","INVERTED VALUE","INVERTED VALUE UNIQUE"}.contains(object.method) ||
            field(indexes,row,"ASC_OR_DESC").toString()=="D")
            object.protectedReason="专用或降序索引需要通过原生 SQL 管理。";
    }
    for (const auto& object : objects) table.objects<<object;
    return table;
}

QString readHanaViewDefinition(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                               const Cancellation& cancel) {
    const auto rows=read(db,"SELECT DEFINITION FROM SYS.VIEWS WHERE SCHEMA_NAME=? AND VIEW_NAME=?",scope(node),cancel);
    if (rows.rows.size()!=1) fail("SAP HANA 视图定义不可用。");
    auto definition=rows.rows.front().value(0).toString().trimmed();
    if (definition.isEmpty()) fail("SAP HANA 未返回完整视图定义。");
    if (!definition.startsWith("CREATE",Qt::CaseInsensitive) && !definition.startsWith("ALTER",Qt::CaseInsensitive))
        definition="CREATE VIEW "+tableQualifiedName(profile,node)+" AS\n"+definition;
    return definition;
}

QString exportHanaSchema(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                         const TaskContext& context) {
    try {
        if (node.kind!="schema" || node.schema.isEmpty() || isSystemCatalogNode(K::SapHana,node))
            fail("请选择 SAP HANA 用户 Schema。");
        auto scoped=profile;
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        const auto results=read(*db,"SELECT TABLE_NAME FROM SYS.TABLES WHERE SCHEMA_NAME=? AND IS_TEMPORARY='FALSE' "
                                    "AND TABLE_TYPE IN ('ROW','COLUMN') ORDER BY TABLE_NAME",{node.schema},context.cancel);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const auto write=[&](QString text) {
            if (context.cancel->load()) fail("导出已停止。");
            text=text.trimmed();
            if (!text.endsWith(';')) text+=';';
            const auto bytes=(text+"\n\n").toUtf8();
            if (file.write(bytes)!=bytes.size()) fail(file.errorString());
        };
        write("CREATE SCHEMA "+quoteIdentifier(node.schema,K::SapHana));
        CatalogNode sequenceFolder=node;
        sequenceFolder.kind="sequences";
        const auto sequences=loadCatalog(*db,scoped,sequenceFolder,context.cancel);
        if (!sequences.error.isEmpty()) fail(sequences.error);
        if (sequences.cancelled || sequences.truncated) fail("序列目录读取不完整。");
        for (const auto& sequence : sequences.nodes)
            write(readSourceDefinition(*db,scoped,sequence,context.cancel).sql);
        QVector<TableDefinition> originals;
        for (const auto& row : results.rows) {
            auto tableNode=node;
            tableNode.kind="table";
            tableNode.object=row.value(0).toString();
            auto definition=readHanaTable(*db,scoped,tableNode,context.cancel,true);
            if (std::any_of(definition.columns.cbegin(),definition.columns.cend(),[](const auto& col) {
                    return !col.protectedReason.isEmpty();
                }) || std::any_of(definition.objects.cbegin(),definition.objects.cend(),[](const auto& object) {
                    return !object.protectedReason.isEmpty();
                }))
                fail("包含专用生成字段或索引的表请使用 SAP HANA 原生转储："+definition.node.object);
            auto base=definition;
            base.objects.clear();
            write(createTableSql(scoped,base));
            originals<<definition;
            if (context.report) context.report({originals.size(),results.rows.size(),TaskUnit::Items,"导出 SAP HANA 表"});
        }
        for (auto table : originals) {
            TableDefinition base=table;
            base.objects.clear();
            for (const auto& sql : tableObjectCreates(scoped,base,table)) write(sql);
            for (const auto& sql : tablePropertySql(scoped,{},table)) write(sql);
        }
        QMap<QString,QString> definitions;
        for (const auto& kind : QStringList{"views","functions","procedures","triggers"}) {
            auto folder=node;
            folder.kind=kind;
            const auto objects=loadCatalog(*db,scoped,folder,context.cancel);
            if (!objects.error.isEmpty()) fail(objects.error);
            if (objects.cancelled || objects.truncated) fail("Schema 对象目录读取不完整。");
            for (const auto& object : objects.nodes) {
                if (object.object.isEmpty()) continue;
                if (definitions.contains(object.object)) fail("存在同名对象，请使用 SAP HANA 原生转储。");
                definitions.insert(object.object,readSourceDefinition(*db,scoped,object,context.cancel).sql);
            }
        }
        QMultiMap<QString,QString> requirements;
        const auto dependencies=read(*db,"SELECT BASE_OBJECT_NAME,DEPENDENT_OBJECT_NAME FROM SYS.OBJECT_DEPENDENCIES "
            "WHERE BASE_SCHEMA_NAME=? AND DEPENDENT_SCHEMA_NAME=?",{node.schema,node.schema},context.cancel);
        for (const auto& edge : dependencies.rows) {
            const auto base=edge.value(0).toString();
            const auto dependent=edge.value(1).toString();
            if (base!=dependent && definitions.contains(base) && definitions.contains(dependent))
                requirements.insert(dependent,base);
        }
        while (!definitions.isEmpty()) {
            bool emitted=false;
            for (auto object=definitions.begin();object!=definitions.end();) {
                if (requirements.contains(object.key())) { ++object; continue; }
                write(object.value());
                const auto name=object.key();
                object=definitions.erase(object);
                for (auto entry=requirements.begin();entry!=requirements.end();)
                    if (entry.value()==name) entry=requirements.erase(entry);
                    else ++entry;
                emitted=true;
            }
            if (!emitted) fail("Schema 中存在循环对象依赖，请使用 SAP HANA 原生转储。");
        }
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
