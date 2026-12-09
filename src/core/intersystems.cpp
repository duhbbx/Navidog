#include "quesail/intersystems.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database_tools.hpp"
#include "jdbc_catalog.hpp"
#include "table_design_internal.hpp"

#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QSaveFile>
#include <QVersionNumber>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
QString identifier(const QString& name, K kind) {
    if (name.isEmpty() || name.size()>128 || name.contains(QChar::Null))
        fail("请选择完整的 InterSystems 对象名。");
    return quoteIdentifier(name,kind);
}
QString literal(QString value) {
    if (value.contains(QChar::Null)) fail("文本不能包含空字符。");
    return "'"+value.replace("'","''")+"'";
}
QueryResult checked(QueryResult result,const Cancellation& cancel) {
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("InterSystems 目录超过完整读取上限。");
    return result;
}
QueryResult query(Database& db,const QString& sql,const QVector<QVariant>& args,const Cancellation& cancel,
                  int maximumRows=10000,int maximumCell=8192) {
    return checked(db.executeBound(sql,args,{maximumRows,8*1024*1024,maximumCell},cancel),cancel);
}
QStringList readJDBCColumns(const QueryResult& result) {
    QStringList names=result.columns;
    for (auto& name:names) name=name.toUpper();
    return names;
}
QString formatList(const QStringList& names,K kind) {
    QStringList quoted;
    for (const auto& name:names) quoted<<identifier(name,kind);
    if (quoted.isEmpty()) fail("请选择字段。");
    return quoted.join(", ");
}
QString fieldType(const TableColumn& field) {
    static const QRegularExpression allowed(
        R"(\A[\p{L}%][\p{L}0-9_.%]*(?: [\p{L}0-9_]+)*(?:\(\d+(?:\s*,\s*\d+)?\))?\z)");
    const auto type=field.type.simplified();
    if (!allowed.match(type).hasMatch()) fail("字段类型无效："+field.name);
    static const QRegularExpression modifiers(R"(\b(?:DEFAULT|NULL|CHECK|CONSTRAINT|REFERENCES|PRIMARY|UNIQUE|COLLATE|COMPUTECODE|IDENTITY|DESCRIPTION)\b)",
        QRegularExpression::CaseInsensitiveOption);
    if (modifiers.match(type).hasMatch()) fail("字段类型请使用独立设置项："+field.name);
    return type;
}
QString collation(const QString& value) {
    if (value.isEmpty()) return {};
    const auto name=value.toUpper();
    if (!QStringList{"EXACT","UPPER","SQLUPPER","TRUNCATE","SQLSTRING","%EXACT","%UPPER","%SQLUPPER","%TRUNCATE","%SQLSTRING"}.contains(name))
        fail("选择 InterSystems 支持的排序方式。");
    return " COLLATE "+name;
}
QString fieldDefinition(const TableColumn& field,K kind) {
    if (!field.generatedExpression.isEmpty() || !field.attributes.isEmpty())
        fail("请使用 InterSystems 原生 SQL 设置生成表达式或扩展字段属性。");
    if (!field.defaultExpression.isEmpty()) design::expression(field.defaultExpression,kind);
    if (field.autoIncrement && !field.defaultExpression.isEmpty()) fail("IDENTITY 字段不能同时配置默认值。");
    return identifier(field.name,kind)+" "+(field.autoIncrement?QString("IDENTITY"):fieldType(field)+collation(field.collation))+
        (field.comment.isEmpty()?QString{}:" %DESCRIPTION "+literal(field.comment))+
        (field.defaultExpression.isEmpty()?QString{}:" DEFAULT ("+field.defaultExpression+")")+
        (field.nullable && field.primaryKey==0?"":" NOT NULL");
}
QString referentialAction(const QString& input) {
    const auto action=input.isEmpty()?QString("NO ACTION"):input.toUpper();
    if (!QStringList{"NO ACTION","CASCADE","SET NULL","SET DEFAULT"}.contains(action))
        fail("InterSystems 外键动作无效。");
    return action;
}
QString objectDefinition(const CatalogNode& node,const TableObject& object,K kind) {
    const auto name=identifier(object.name,kind);
    if (object.kind==TableObjectKind::Index) {
        if (!object.predicate.isEmpty() || !object.comment.isEmpty()) fail("InterSystems 索引不接受筛选条件或独立注释。");
        const auto method=object.method.toUpper();
        if (!QStringList{"","INDEX","BITMAP","BITSLICE","COLUMNAR"}.contains(method) ||
            (object.unique && method!="" && method!="INDEX"))
            fail("索引类别不支持。");
        if (method=="COLUMNAR" && kind==K::Cache) fail("Caché 不支持列式索引。");
        const auto columns=object.columns.isEmpty()?parseIdentifierList(object.expression,kind):object.columns;
        return "CREATE "+QString(object.unique?"UNIQUE ":method.isEmpty() || method=="INDEX"?QString{}:method+" ")+
            "INDEX "+name+" ON TABLE "+interSystemsRelationName(node,kind)+" ("+formatList(columns,kind)+")";
    }
    if (object.kind==TableObjectKind::ForeignKey) {
        if (object.deferrable || object.initiallyDeferred ||
            (!object.referenceDatabase.isEmpty() && object.referenceDatabase.compare(node.database,Qt::CaseInsensitive)) ||
            object.columns.size()!=object.referenceColumns.size())
            fail("InterSystems 外键需要同一命名空间中等长字段，且不接受延迟约束。");
        auto target=node;
        target.schema=object.referenceSchema.isEmpty()?node.schema:object.referenceSchema;
        target.object=object.referenceTable;
        return "CONSTRAINT "+name+" FOREIGN KEY ("+formatList(object.columns,kind)+") REFERENCES "+
            interSystemsRelationName(target,kind)+" ("+formatList(object.referenceColumns,kind)+") ON DELETE "+
            referentialAction(object.onDelete)+" ON UPDATE "+referentialAction(object.onUpdate);
    }
    fail("此引擎不支持 SQL CHECK 约束。触发器在源码编辑器中管理。");
}
QString primaryDefinition(const TableDefinition& table,K kind) {
    QStringList names;
    for (const auto index:primaryKeyColumns(table)) names<<table.columns[index].name;
    if (names.isEmpty()) return {};
    return (table.primaryKeyName.isEmpty()?QString{}:"CONSTRAINT "+identifier(table.primaryKeyName,kind)+" ")+
        "PRIMARY KEY ("+formatList(names,kind)+")";
}
QString createTable(const TableDefinition& table,const CatalogNode& node,K kind) {
    if (table.columns.isEmpty()) fail("至少需要一个字段。");
    QStringList fields;
    QSet<QString> names;
    for (const auto& column:table.columns) {
        if (names.contains(column.name.toCaseFolded())) fail("字段名称重复："+column.name);
        names.insert(column.name.toCaseFolded());
        fields<<fieldDefinition(column,kind);
    }
    const auto key=primaryDefinition(table,kind);
    if (!key.isEmpty()) fields<<key;
    for (const auto& object:table.objects)
        if (object.kind==TableObjectKind::ForeignKey) fields<<objectDefinition(node,object,kind);
        else if (object.kind!=TableObjectKind::Index) fail("请在表创建后使用相应的对象编辑器。");
    if (!table.comment.isEmpty()) fields.prepend("%DESCRIPTION "+literal(table.comment));
    return "CREATE TABLE "+interSystemsRelationName(node,kind)+" (\n  "+fields.join(",\n  ")+"\n)";
}
void addJDBCIndexes(Database& db,TableDefinition& table,K kind,const Cancellation& cancel) {
    const auto result=checked(db.jdbcMetadata(JdbcMetadata::Indexes,table.node.schema,table.node.object,
        {4096,4*1024*1024,8192},cancel),cancel);
    const auto names=readJDBCColumns(result);
    QMap<QString,TableObject> objects;
    QMap<QString,QMap<int,QString>> fields;
    for (const auto& row:result.rows) {
        const auto get=[&](const QString& name){return row.value(names.indexOf(name));};
        const auto name=get("INDEX_NAME").toString();
        if (get("TABLE_SCHEM").toString().compare(table.node.schema,Qt::CaseInsensitive) ||
            get("TABLE_NAME").toString().compare(table.node.object,Qt::CaseInsensitive) ||
            name.isEmpty() || name.compare(table.primaryKeyName,Qt::CaseInsensitive)==0)
            continue;
        auto& object=objects[name];
        object.kind=TableObjectKind::Index;
        object.name=object.originalName=name;
        object.unique=!get("NON_UNIQUE").toBool();
        const auto column=get("COLUMN_NAME").toString();
        const auto position=get("ORDINAL_POSITION").toInt();
        if (position<=0 || column.isEmpty()) object.protectedReason="索引目录没有公开完整字段。";
        else fields[name][position]=column;
    }
    if (objects.isEmpty() && table.primaryKeyName.isEmpty()) return;
    const auto native=query(db,"SELECT Name,SqlName,Type,IdKey,PrimaryKey,Origin,Internal,Extent FROM %Dictionary.CompiledIndex WHERE parent=?",
        {table.node.tableProperties.value("interSystemsClass")},cancel);
    QSet<QString> verified;
    for (const auto& row:native.rows) {
        const auto sqlName=row.value(1).toString();
        const auto key=sqlName.isEmpty()?row.value(0).toString():sqlName;
        const auto match=std::find_if(objects.begin(),objects.end(),[&](const auto& object) {
            return object.name.compare(key,Qt::CaseInsensitive)==0;
        });
        const auto className=table.node.tableProperties.value("interSystemsClass").toString();
        if (row.value(4).toBool() && table.primaryKeyName.compare(key,Qt::CaseInsensitive)==0 &&
            (row.value(3).toBool() || row.value(5).toString()!=className))
            table.node.tableProperties["interSystemsProtectedPrimaryKey"]=true;
        if (match==objects.end()) continue;
        verified.insert(match->name);
        const auto type=row.value(2).toString().toUpper();
        match->method=type;
        if (row.value(3).toBool() || row.value(4).toBool() ||
            row.value(5).toString()!=className || row.value(6).toBool() || row.value(7).toBool() ||
            !QStringList{"INDEX","BITMAP","BITSLICE","COLUMNAR",""}.contains(type))
            match->protectedReason="生成、继承或专有索引通过类定义管理。";
    }
    for (auto object:objects) {
        if (!verified.contains(object.name)) object.protectedReason="索引没有可核对的类定义。";
        object.columns=QStringList(fields.value(object.name).values());
        if (!object.columns.isEmpty()) object.expression=formatList(object.columns,kind);
        if (object.protectedReason.isEmpty()) object.sql=objectDefinition(table.node,object,kind);
        table.objects<<object;
    }
}
void addJDBCForeignKeys(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto result=checked(db.jdbcMetadata(JdbcMetadata::ImportedKeys,table.node.schema,table.node.object,
        {4096,4*1024*1024,8192},cancel),cancel);
    const auto names=readJDBCColumns(result);
    QMap<QString,TableObject> objects;
    QMap<QString,QMap<int,QPair<QString,QString>>> fields;
    const auto action=[](int code) {
        switch(code) {
        case 0: return QString("CASCADE");
        case 2: return QString("SET NULL");
        case 4: return QString("SET DEFAULT");
        default: return QString("NO ACTION");
        }
    };
    for (const auto& row:result.rows) {
        const auto get=[&](const QString& name){return row.value(names.indexOf(name));};
        if (get("FKTABLE_SCHEM").toString().compare(table.node.schema,Qt::CaseInsensitive) ||
            get("FKTABLE_NAME").toString().compare(table.node.object,Qt::CaseInsensitive)) continue;
        const auto name=get("FK_NAME").toString();
        if (name.isEmpty() || get("KEY_SEQ").toInt()<1) fail("外键目录不完整。");
        auto& object=objects[name];
        object.kind=TableObjectKind::ForeignKey;
        object.name=object.originalName=name;
        object.referenceSchema=get("PKTABLE_SCHEM").toString();
        object.referenceTable=get("PKTABLE_NAME").toString();
        object.onUpdate=action(get("UPDATE_RULE").toInt());
        object.onDelete=action(get("DELETE_RULE").toInt());
        fields[name][get("KEY_SEQ").toInt()]={get("FKCOLUMN_NAME").toString(),get("PKCOLUMN_NAME").toString()};
    }
    for (auto object:objects) {
        const auto mapping=fields.value(object.name);
        for (const auto& pair:mapping) {
            object.columns<<pair.first;
            object.referenceColumns<<pair.second;
        }
        table.objects<<object;
    }
}
} // namespace

bool interSystemsSystemSchema(const QString& name) {
    return name.startsWith('%') || QStringList{"information_schema","sys","security","config","backup",
        "journal","oauth2","monitortools","sqlci","sqlciperformance","sqlcistats"}.contains(name.toLower());
}
bool interSystemsSupportsSchemaDdl(const QString& serverVersion) {
    static const QRegularExpression version(R"(\b(20\d{2}\.\d+)\b)");
    const auto match=version.match(serverVersion);
    return match.hasMatch() && QVersionNumber::fromString(match.captured(1))>=QVersionNumber(2022,3);
}
QString interSystemsNamespaceSql(K kind,NamespaceKind type,const QString& name,bool drop,bool cascade) {
    const bool schema=type==NamespaceKind::Schema;
    static const QRegularExpression databaseName(R"(\A[A-Za-z][A-Za-z0-9_]{0,62}\z)");
    static const QRegularExpression dropName(R"(\A[A-Za-z][A-Za-z0-9_-]{0,62}\z)");
    static const QRegularExpression schemaName(R"(\A\p{L}[\p{L}0-9_]{0,127}\z)");
    if (schema ? !schemaName.match(name).hasMatch() || interSystemsSystemSchema(name) :
        !(drop?dropName:databaseName).match(name).hasMatch() || name.compare("USER",Qt::CaseInsensitive)==0)
        fail("请选择有效的用户命名空间或 Schema 名称。");
    if ((!schema && cascade) || (schema && kind!=K::Iris)) fail("此命名空间操作不适用。");
    return QString(drop?"DROP ":"CREATE ")+(schema?"SCHEMA ":"DATABASE ")+identifier(name,kind)+
        (drop && schema ? (cascade?" CASCADE":" RESTRICT") : "")+";";
}
CatalogResult loadInterSystemsNamespaces(const ConnectionProfile& profile,const Cancellation& cancel) {
    CatalogResult out;
    QMap<QString,CatalogNode> namespaces;
    if (!profile.database.isEmpty()) {
        CatalogNode local;
        local.kind="database"; local.name=local.database=profile.database; local.expandable=true;
        local.detail="InterSystems 命名空间";
        namespaces.insert(local.database.toCaseFolded(),local);
    }
    auto system=profile;
    system.database="%SYS";
    system.advanced.initialSql.clear();
    try {
        auto db=connectDatabase(system);
        const auto result=query(*db,"SELECT Name,Globals,Routines,TempGlobals FROM Config.Namespaces ORDER BY Name",{},cancel,2049,1024);
        for (const auto& row:result.rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            CatalogNode node;
            node.kind="database"; node.name=node.database=name; node.expandable=true;
            node.detail="InterSystems 命名空间";
            node.tableProperties["interSystemsGlobals"]=row.value(1);
            node.tableProperties["interSystemsRoutines"]=row.value(2);
            node.tableProperties["interSystemsTempGlobals"]=row.value(3);
            namespaces.insert(name.toCaseFolded(),node);
        }
    } catch (const std::exception& error) {
        if (cancel->load()) { out.cancelled=true; return out; }
        if (namespaces.isEmpty()) { out.error=QString::fromUtf8(error.what()); return out; }
    }
    out.nodes=QVector<CatalogNode>(namespaces.cbegin(),namespaces.cend());
    return out;
}
CatalogResult loadInterSystemsSchemas(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                     const Cancellation& cancel) {
    const auto result=checked(db.jdbcMetadata(JdbcMetadata::Schemas,{},{},{10000,4*1024*1024,2048},cancel),cancel);
    const int column=readJDBCColumns(result).indexOf("TABLE_SCHEM");
    if (column<0) fail("JDBC Schema 目录格式无效。");
    QMap<QString,QString> names;
    for (const auto& row:result.rows) {
        const auto name=row.value(column).toString();
        if (!name.isEmpty()) names.insert(name.toCaseFolded(),name);
    }
    if (profile.driver==K::Iris && interSystemsSupportsSchemaDdl(db.serverVersion())) {
        const auto packages=db.execute("SELECT SqlName FROM %Dictionary.PackageDefinition WHERE SqlName IS NOT NULL",
            {10000,2*1024*1024,1024},cancel);
        if (packages.cancelled || cancel->load()) fail("操作已停止。");
        if (packages.error.isEmpty() && !packages.truncated && !packages.cellTruncated) {
            for (const auto& row:packages.rows) {
                const auto name=row.value(0).toString();
                if (!name.isEmpty() && !names.contains(name.toCaseFolded())) names.insert(name.toCaseFolded(),name);
            }
        }
    }
    CatalogResult out;
    for (const auto& schema:names) {
        auto node=parent;
        node.kind="schema"; node.name=node.schema=schema; node.expandable=true;
        node.database=parent.database.isEmpty()?profile.database:parent.database;
        node.detail.clear();
        out.nodes<<node;
    }
    return out;
}
QString interSystemsRelationName(const CatalogNode& node,K kind) {
    return identifier(node.schema,kind)+"."+identifier(node.object,kind);
}
QString interSystemsPageSql(const QStringList& projection,const QString& from,const QStringList& order,
                           qint64 offset,int count,const QString& rowIdAlias) {
    if (count<1 || offset<0 || offset>2147483647LL-count || projection.isEmpty()) fail("InterSystems 分页范围无效。");
    const auto columns=projection.join(", ");
    const auto quotedId=rowIdAlias.isEmpty()?QString{}:identifier(rowIdAlias,K::Iris);
    const auto id=quotedId.isEmpty()?QString{}:", "+quotedId;
    const auto select="SELECT TOP "+QString::number(offset+count)+" "+columns+
        (id.isEmpty()?QString{}:", %ID AS "+quotedId)+from+
        (order.isEmpty()?QString{}:" ORDER BY "+order.join(", "));
    if (!offset) return select;
    if (order.isEmpty()) fail("请先为视图选择可排序字段。");
    return "SELECT "+columns+id+" FROM ("+select+") ndg_page WHERE %VID > "+QString::number(offset)+" ORDER BY %VID";
}
QString interSystemsTableGrantSql(const ConnectionProfile& profile,const TableTask& task) {
    const auto k=profile.driver;
    static const QSet<QString> supported{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","%ALTER"};
    QStringList privileges;
    for (auto privilege:task.privileges) {
        privilege=privilege.trimmed().toUpper();
        if (!supported.contains(privilege)) fail("InterSystems 表权限不支持："+privilege);
        if (!privileges.contains(privilege)) privileges<<privilege;
    }
    if (privileges.isEmpty()) fail("请选择表权限。");
    return QString(task.revoke?"REVOKE ":"GRANT ")+privileges.join(", ")+" ON "+
        interSystemsRelationName(task.node,k)+(task.revoke?" FROM ":" TO ")+identifier(task.grantee,k);
}
QString interSystemsNativeDdl(Database& db,const QString& schema,const QString& relation,const Cancellation& cancel) {
    const auto safe=[](const QString& part) {
        return part=="*" || (!part.isEmpty() && !part.contains(QChar::Null) &&
            !part.contains('*') && !part.contains(',') && part.size()<=128);
    };
    if (!safe(schema) || !safe(relation)) fail("请选择可精确导出的 InterSystems SQL 对象。");
    const auto rows=checked(db.irisSource({IrisSourceAction::ExportDdl,schema,relation,{},{}},cancel),cancel).rows;
    if (rows.size()!=1 || rows.front().size()!=7 || !rows.front().value(5).toString().isEmpty())
        fail("未能完整读取原生 SQL 结构。");
    return rows.front().value(0).toString();
}
QString interSystemsCatalogDdl(Database& db,const ConnectionProfile& profile,const CatalogNode& scope,
                               const Cancellation& cancel) {
    if (profile.driver!=K::Cache || (scope.kind!="database" && scope.kind!="schema") ||
        isSystemCatalogNode(profile.driver,scope) || (scope.kind=="schema" && scope.schema.isEmpty()))
        fail("请选择 Caché 用户命名空间或 Schema。");
    const auto filter=scope.kind=="schema"?" WHERE TABLE_SCHEMA=?":QString{};
    const auto args=scope.kind=="schema"?QVector<QVariant>{scope.schema}:QVector<QVariant>{};
    const auto rows=query(db,"SELECT TABLE_SCHEMA,TABLE_NAME,TABLE_TYPE FROM INFORMATION_SCHEMA.TABLES"+filter+
        " ORDER BY TABLE_SCHEMA,TABLE_NAME",args,cancel,2048);
    using Relation=QPair<QString,QString>;
    const auto key=[](const QString& schema,const QString& name) -> Relation {
        return {schema.toCaseFolded(),name.toCaseFolded()};
    };
    QMap<Relation,CatalogNode> views;
    QStringList tables, keys, definitions;
    for (const auto& row:rows.rows) {
        CatalogNode target;
        target.database=profile.database;
        target.schema=row.value(0).toString();
        target.object=target.name=row.value(1).toString();
        const auto type=row.value(2).toString().toUpper();
        target.kind=type.endsWith("VIEW")?"view":"table";
        if (isSystemCatalogNode(profile.driver,target) || (type!="TABLE" && type!="BASE TABLE" && type!="VIEW")) continue;
        if (target.kind=="view") {
            views.insert(key(target.schema,target.object),target);
            continue;
        }
        auto table=readInterSystemsTable(db,profile,target,cancel,true);
        if (!table.node.tableProperties.value("interSystemsDdlAllowed").toBool())
            fail("请从类工程导出投影表 "+interSystemsRelationName(target,profile.driver)+" 后再迁移。");
        for (const auto& field:table.columns) {
            if ((!interSystemsScalar(field) || !field.protectedReason.isEmpty()) && !field.autoIncrement)
                fail("请从类工程导出包含专有字段的表 "+interSystemsRelationName(target,profile.driver)+"。");
        }
        for (auto it=table.objects.begin();it!=table.objects.end();) {
            if (it->kind==TableObjectKind::ForeignKey) {
                keys<<"ALTER TABLE "+interSystemsRelationName(target,profile.driver)+" ADD "+
                    objectDefinition(target,*it,profile.driver)+";";
                it=table.objects.erase(it);
            } else {
                ++it;
            }
        }
        tables<<interSystemsTableDdl(profile,table,target);
    }
    if (!views.isEmpty()) {
        const auto dependencies=query(db,"SELECT VIEW_SCHEMA,VIEW_NAME,TABLE_SCHEMA,TABLE_NAME "
            "FROM INFORMATION_SCHEMA.VIEW_TABLE_USAGE"+
            (args.isEmpty()?QString{}:" WHERE VIEW_SCHEMA=?"),args,cancel,32768);
        QMap<Relation,QSet<Relation>> pending;
        for (const auto& row:dependencies.rows) {
            const auto child=key(row.value(0).toString(),row.value(1).toString());
            const auto parent=key(row.value(2).toString(),row.value(3).toString());
            if (views.contains(child) && views.contains(parent)) pending[child].insert(parent);
        }
        while (!views.isEmpty()) {
            const auto next=std::find_if(views.cbegin(),views.cend(),[&](const CatalogNode& view) {
                return pending.value(key(view.schema,view.object)).isEmpty();
            });
            if (next==views.cend()) fail("视图依赖无法排序，未写出不完整结构。");
            const auto source=readInterSystemsView(db,profile,*next,cancel);
            if (source.creationContext.value("readOnlyDefinition").toBool())
                fail("请从类工程导出投影视图 "+interSystemsRelationName(*next,profile.driver)+"。");
            definitions<<source.sql;
            const auto emitted=next.key();
            views.remove(emitted);
            for (auto& deps:pending) deps.remove(emitted);
        }
    }
    return "-- Caché SQL table, key, index and view definitions\n"
        "-- Class source, triggers, routines, permissions and data require separate export.\n\n"+
        (tables+keys+definitions).join("\n\n")+"\n";
}
QString exportInterSystemsStructure(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                                    const TaskContext& task) {
    try {
        if (!isInterSystems(profile.driver) || profile.http.enabled || path.isEmpty() ||
            !QStringList{"database","schema"}.contains(node.kind) || isSystemCatalogNode(profile.driver,node))
            fail("请选择 InterSystems 用户命名空间或 Schema。");
        auto scoped=scopeDatabase(profile,node);
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        QString sql;
        if (profile.driver==K::Iris) {
            sql=interSystemsNativeDdl(*db,node.kind=="database"?QString("*"):node.schema,"*",task.cancel);
        } else {
            sql=interSystemsCatalogDdl(*db,scoped,node,task.cancel);
        }
        if (task.cancel->load()) fail("已停止导出。");
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto bytes=sql.toUtf8();
        if (output.write(bytes)!=bytes.size() || !output.commit()) fail(output.errorString());
        if (task.report) task.report({1,1,TaskUnit::Items,"已保存 InterSystems SQL 结构"});
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
MetadataSnapshot collectInterSystemsSearch(Database& db,const ConnectionProfile& profile,const QString& schema,
                                          bool code,bool indexes,bool includeSystem,const Cancellation& cancel) {
    auto out=collectJdbcMetadata(db,profile,schema,cancel,true);
    out.commentsRead=out.commentsComplete=out.definitionsRead=out.definitionsComplete=true;
    out.objects.erase(std::remove_if(out.objects.begin(),out.objects.end(),[](const auto& object) {
        return object.kind=="function" || object.kind=="procedure";
    }),out.objects.end());
    const auto filter=[&](const QString& field) {
        return schema.isEmpty() ? QString{} : " WHERE "+field+"=?";
    };
    const auto args=schema.isEmpty()?QVector<QVariant>{}:QVector<QVariant>{schema};
    const auto allowed=[&](const QString& owner) {return includeSystem || !interSystemsSystemSchema(owner);};
    QMap<QPair<QString,QString>,int> relations;
    for (int index=0; index<out.objects.size(); ++index) {
        const auto& object=out.objects[index];
        if (object.kind=="table" || object.kind=="view")
            relations.insert({object.schema.toCaseFolded(),object.name.toCaseFolded()},index);
    }
    const auto descriptions=query(db,"SELECT TABLE_SCHEMA,TABLE_NAME,DESCRIPTION FROM INFORMATION_SCHEMA.TABLES"+
        filter("TABLE_SCHEMA"),args,cancel,20000);
    for (const auto& row:descriptions.rows) {
        const auto found=relations.constFind({row.value(0).toString().toCaseFolded(),row.value(1).toString().toCaseFolded()});
        if (found!=relations.cend()) out.objects[*found].comments=row.value(2).toString();
    }
    auto add=[&](const QString& kind,const QString& owner,const QString& name,const QString& key={}) -> MetadataObject& {
        MetadataObject object;
        object.kind=kind; object.database=profile.database; object.schema=owner; object.name=name; object.key=key;
        out.objects<<std::move(object);
        return out.objects.last();
    };
    if (schema.isEmpty() && !profile.database.isEmpty()) add("database",{},profile.database);
    CatalogNode parent;
    parent.kind="database"; parent.database=profile.database;
    for (const auto& node:loadInterSystemsSchemas(db,profile,parent,cancel).nodes)
        if (allowed(node.schema) && (schema.isEmpty() || schema.compare(node.schema,Qt::CaseInsensitive)==0))
            add("schema",node.schema,node.schema);
    const auto routineCode=code ? QString(",ROUTINE_DEFINITION") : QString{};
    const auto triggerCode=code ? QString(",ACTION_STATEMENT") : QString{};
    const auto routines=query(db,"SELECT ROUTINE_SCHEMA,ROUTINE_NAME,ROUTINE_TYPE,CLASSNAME,METHOD_OR_QUERY_NAME,ROUTINE_BODY"+
        routineCode+" FROM INFORMATION_SCHEMA.ROUTINES"+filter("ROUTINE_SCHEMA"),args,cancel,10000,32768);
    const auto triggers=query(db,"SELECT TABLE_SCHEMA,TABLE_NAME,TRIGGER_NAME,ACTION_TIMING,EVENT_MANIPULATION"+
        triggerCode+" FROM INFORMATION_SCHEMA.TRIGGERS"+filter("TABLE_SCHEMA"),args,cancel,10000,65536);
    int nativeReads=0;
    const auto decorate=[&](MetadataObject& object,const QString& body) {
        if (!code) return;
        if (body.isEmpty() && nativeReads<128) {
            ++nativeReads;
            try {
                CatalogNode node;
                node.kind=object.kind; node.database=object.database; node.schema=object.schema;
                node.object=node.name=object.name; node.key=object.key;
                object.definition=readSourceDefinition(db,profile,node,cancel).sql;
            } catch (const std::exception&) { if (cancel->load()) throw; }
        }
        if (object.definition.isEmpty()) object.definition=body;
        if (object.definition.isEmpty()) out.definitionsComplete=false;
    };
    for (const auto& row:routines.rows) {
        const auto owner=row.value(0).toString(),name=row.value(1).toString();
        if (name.isEmpty() || !allowed(owner)) continue;
        auto& object=add(row.value(2).toString()=="FUNCTION"?"function":"procedure",owner,name,
            row.value(3).toString()+"||"+row.value(4).toString());
        decorate(object,row.value(6).toString());
    }
    QSet<QStringList> triggerIdentities;
    for (const auto& row:triggers.rows) {
        const auto owner=row.value(0).toString(),name=row.value(2).toString(),table=row.value(1).toString();
        const QStringList key{owner,table,name};
        if (name.isEmpty() || !allowed(owner) || triggerIdentities.contains(key)) continue;
        triggerIdentities.insert(key);
        auto& object=add("trigger",owner,name,table);
        object.packageName=table;
        object.type=row.value(3).toString()+" "+row.value(4).toString();
        decorate(object,row.value(5).toString());
    }
    if (indexes) {
        const auto result=query(db,"SELECT t.TABLE_SCHEMA,t.TABLE_NAME,i.Name,i.SqlName FROM INFORMATION_SCHEMA.TABLES t "
            "JOIN %Dictionary.CompiledIndex i ON i.parent=t.CLASSNAME"+filter("t.TABLE_SCHEMA"),args,cancel,20000);
        for (const auto& row:result.rows) {
            const auto owner=row.value(0).toString();
            if (!allowed(owner)) continue;
            const auto sqlName=row.value(3).toString();
            auto& object=add("index",owner,sqlName.isEmpty()?row.value(2).toString():sqlName);
            object.packageName=row.value(1).toString();
        }
    }
    out.routinesComplete=true;
    out.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return out;
}
bool interSystemsScalar(const TableColumn& column) {
    const auto type=column.type.simplified().toUpper().section('(',0,0);
    static const QSet<QString> types{"BIT","BOOLEAN","TINYINT","SMALLINT","INT","INTEGER","BIGINT","DECIMAL","NUMERIC",
        "DOUBLE","DOUBLE PRECISION","REAL","FLOAT","MONEY","SMALLMONEY","CHAR","VARCHAR","NCHAR","NVARCHAR",
        "CHARACTER","CHARACTER VARYING","DATE","TIME","DATETIME","TIMESTAMP","SMALLDATETIME","GUID","UNIQUEIDENTIFIER"};
    return types.contains(type);
}
TableDefinition readInterSystemsTable(Database& db,const ConnectionProfile& profile,const CatalogNode& input,
                                     const Cancellation& cancel,bool details) {
    auto node=input;
    if (node.database.isEmpty()) node.database=profile.database;
    interSystemsRelationName(node,profile.driver);
    const auto shardColumn=profile.driver==K::Iris ? QString(",IS_SHARDED") : QString{};
    const auto result=query(db,"SELECT TABLE_SCHEMA,TABLE_NAME,TABLE_TYPE,CLASSNAME,IS_INSERTABLE_INTO,DESCRIPTION,OWNER"+
        shardColumn+" FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",
        {node.schema,node.object},cancel,2);
    if (result.rows.size()!=1) fail("未确认唯一的 InterSystems 关系。");
    const auto row=result.rows.front();
    node.schema=row.value(0).toString(); node.object=row.value(1).toString();
    const auto type=row.value(2).toString().toUpper();
    const bool view=type.endsWith("VIEW");
    if ((input.kind=="view")!=view) fail("关系类型已变化，请刷新目录。");
    const auto className=row.value(3).toString();
    node.tableProperties["interSystemsClass"]=className;
    node.tableProperties["interSystemsOwner"]=row.value(6);
    node.tableProperties["interSystemsDdlAllowed"]=false;
    node.tableProperties["interSystemsWritable"]=false;
    node.key.clear();
    bool supportedClass=false;
    QString physicalRowId;
    if (!className.isEmpty() && !isSystemCatalogNode(profile.driver,node)) {
        const auto classes=db.executeBound("SELECT Name,TimeCreated,TimeChanged,DdlAllowed,Deployed,ClassType,CompileNamespace,SqlRowIdName "
            "FROM %Dictionary.CompiledClass WHERE Name=?", {className},{2,32768,2048},cancel);
        if (classes.cancelled || cancel->load()) fail("操作已停止。");
        if (classes.error.isEmpty() && !classes.truncated && !classes.cellTruncated && classes.rows.size()==1) {
            const auto item=classes.rows.front();
            const auto version=item.value(2).toString(), created=item.value(1).toString();
            const auto classType=item.value(5).toString().toLower();
            const auto home=item.value(6).toString();
            supportedClass=(home.isEmpty() || home.compare(node.database,Qt::CaseInsensitive)==0) &&
                !created.isEmpty() && !version.isEmpty() && className==item.value(0).toString() &&
                (classType==(view?"view":"persistent"));
            if (supportedClass) {
                physicalRowId=item.value(7).toString();
                node.key=className+"|"+created+"|"+version;
                node.tableProperties["interSystemsDdlAllowed"]=item.value(3).toBool() && !item.value(4).toBool();
                const bool transactional=profile.driver!=K::Iris ||
                    row.value(7).toString().compare("NO",Qt::CaseInsensitive)==0;
                node.tableProperties["interSystemsWritable"]=transactional && !view &&
                    (type=="BASE TABLE" || type=="TABLE") && row.value(4).toString().compare("YES",Qt::CaseInsensitive)==0;
            }
        }
    }
    if (!input.key.isEmpty() && input.key!=node.key)
        fail("InterSystems 关系身份已变化，请刷新目录。");
    auto table=readJdbcTable(db,node,cancel,!view,true);
    table.comment=row.value(5).toString();
    table.detailsLoaded=view || details;
    if (!view && supportedClass) {
        const auto props=query(db,"SELECT Name,SqlFieldName,SqlComputed,Calculated,ReadOnly,_Identity,"
            "SqlCollation,Collection,Relationship,Transient FROM %Dictionary.CompiledProperty WHERE parent=?",
            {className},cancel,2048);
        QMap<QString,QVector<QVariant>> byName;
        for (const auto& prop:props.rows) {
            auto name=prop.value(1).toString();
            if (name.isEmpty()) name=prop.value(0).toString();
            byName.insert(name.toCaseFolded(),prop);
        }
        if (physicalRowId.isEmpty()) physicalRowId="ID";
        table.columns.erase(std::remove_if(table.columns.begin(),table.columns.end(),[&](const auto& field) {
            return field.name.compare(physicalRowId,Qt::CaseInsensitive)==0 && !byName.contains(field.name.toCaseFolded());
        }),table.columns.end());
        if (table.columns.isEmpty()) fail("没有可读取的用户字段。");
        // JDBC can return RowID as a fallback key. Read the constraint and its
        // field order from the catalog and omit a key made solely of system RowID.
        table.primaryKeyName.clear();
        for (auto& field:table.columns) field.primaryKey=0;
        const auto primary=query(db,"SELECT CONSTRAINT_NAME,COLUMN_NAME,ORDINAL_POSITION "
            "FROM INFORMATION_SCHEMA.KEY_COLUMN_USAGE WHERE TABLE_SCHEMA=? AND TABLE_NAME=? "
            "AND CONSTRAINT_TYPE='PRIMARY KEY' ORDER BY ORDINAL_POSITION",
            {node.schema,node.object},cancel,2048);
        bool systemRowId=false;
        for (const auto& key:primary.rows) {
            const auto name=key.value(0).toString();
            const auto column=key.value(1).toString();
            const auto ordinal=key.value(2).toInt();
            const auto field=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& item) {
                return item.name.compare(column,Qt::CaseInsensitive)==0;
            });
            if (field==table.columns.end() && primary.rows.size()==1 && ordinal==1 &&
                column.compare(physicalRowId,Qt::CaseInsensitive)==0) {
                systemRowId=true;
                continue;
            }
            if (name.isEmpty() || (!table.primaryKeyName.isEmpty() && name!=table.primaryKeyName) ||
                field==table.columns.end() || field->primaryKey || ordinal<1 || ordinal>primary.rows.size())
                fail("未能核对主键字段。");
            table.primaryKeyName=name;
            field->primaryKey=ordinal;
        }
        if (!systemRowId && primaryKeyColumns(table).size()!=primary.rows.size())
            fail("未能核对主键字段。");
        for (auto& field:table.columns) {
            const auto prop=byName.value(field.name.toCaseFolded());
            if (prop.isEmpty() || prop.value(2).toBool() || prop.value(3).toBool() || prop.value(4).toBool() ||
                !prop.value(7).toString().isEmpty() || prop.value(8).toBool() || prop.value(9).toBool())
                field.protectedReason="系统、计算或对象字段通过类定义管理。";
            if (prop.value(5).toBool()) field.autoIncrement=true;
            if (field.autoIncrement) {
                field.generation="ALWAYS";
                field.protectedReason="IDENTITY 由 InterSystems 生成。";
            }
            field.collation=prop.value(6).toString();
        }
    }
    if (details && !view && !className.isEmpty()) {
        addJDBCIndexes(db,table,profile.driver,cancel);
        addJDBCForeignKeys(db,table,cancel);
        table.detailsLoaded=true;
    }
    return table;
}
QString interSystemsTableDdl(const ConnectionProfile& profile,const TableDefinition& table,const CatalogNode& destination) {
    QStringList statements{createTable(table,destination,profile.driver)};
    for (const auto& object:table.objects) {
        if (!object.protectedReason.isEmpty()) {
            if (object.kind==TableObjectKind::Index && object.name=="%%DDLBEIndex") continue;
            fail("结构包含需要通过所属类导出的对象："+object.name);
        }
        if (object.kind==TableObjectKind::Index) statements<<objectDefinition(destination,object,profile.driver);
    }
    return statements.join(";\n")+";";
}
QStringList interSystemsTableChanges(const ConnectionProfile& profile,const TableDefinition& before,const TableDefinition& after) {
    const auto k=profile.driver;
    const auto& target=after.node;
    const auto name=interSystemsRelationName(target,k);
    if (profile.readOnly || isSystemCatalogNode(k,target) || target.kind!="table" || after.columns.isEmpty())
        fail("请选择可写命名空间的用户表。");
    if (before.exists && (!before.node.tableProperties.value("interSystemsDdlAllowed").toBool() ||
        before.node.key.isEmpty() || before.node.database.compare(target.database,Qt::CaseInsensitive) ||
        before.node.schema!=target.schema || before.node.object!=target.object))
        fail("请重新读取允许 SQL DDL 的原始表。");
    if (!before.exists) {
        QStringList statements{createTable(after,target,k)};
        for (const auto& object:after.objects)
            if (object.kind==TableObjectKind::Index) statements<<objectDefinition(target,object,k);
        return statements;
    }
    if (before.comment!=after.comment) fail("已有表的描述请在所属类定义中修改。");
    const auto alter="ALTER TABLE "+name+" ";
    QStringList statements, oldOrder, newOrder;
    QSet<QString> names, seen;
    for (const auto& field:after.columns) {
        const auto normalized=field.name.toCaseFolded();
        if (names.contains(normalized)) fail("字段名称重复："+field.name);
        names.insert(normalized);
        if (field.originalName.isEmpty()) {
            statements<<alter+"ADD COLUMN "+fieldDefinition(field,k);
            continue;
        }
        const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& col){
            return col.name==field.originalName;
        });
        if (old==before.columns.cend() || seen.contains(old->name)) fail("字段身份已变化。");
        seen.insert(old->name);
        newOrder<<old->name;
        auto edited=field;
        edited.primaryKey=old->primaryKey;
        if (edited==*old) continue;
        if (!old->protectedReason.isEmpty() || old->autoIncrement || edited.autoIncrement ||
            edited.generatedExpression!=old->generatedExpression || edited.attributes!=old->attributes ||
            edited.comment!=old->comment) fail("请通过所属类修改此字段属性："+field.name);
        const auto prefix=alter+"ALTER COLUMN "+identifier(old->name,k)+" ";
        if (field.type!=old->type) statements<<prefix+fieldType(field);
        if (field.nullable!=old->nullable) statements<<prefix+(field.nullable?"NULL":"NOT NULL");
        if (field.collation!=old->collation) {
            if (field.collation.isEmpty()) fail("请选择显式排序规则。");
            statements<<prefix+collation(field.collation).trimmed();
        }
        if (field.defaultExpression!=old->defaultExpression) {
            if (!field.defaultExpression.isEmpty()) design::expression(field.defaultExpression,k);
            statements<<prefix+(field.defaultExpression.isEmpty()?QString("DROP DEFAULT"):
                "SET DEFAULT ("+field.defaultExpression+")");
        }
        if (field.name!=old->name) statements<<prefix+"RENAME "+identifier(field.name,k);
    }
    for (const auto& old:before.columns) {
        if (seen.contains(old.name)) oldOrder<<old.name;
        else {
            if (!old.protectedReason.isEmpty() || old.autoIncrement) fail("不能通过 SQL 设计器删除此字段："+old.name);
            statements<<alter+"DROP COLUMN "+identifier(old.name,k)+" RESTRICT";
        }
    }
    if (oldOrder!=newOrder) fail("已有字段的物理顺序由所属类管理。");
    QStringList oldFields, newFields;
    for (const auto index:primaryKeyColumns(before)) oldFields<<before.columns[index].name;
    for (const auto index:primaryKeyColumns(after)) {
        const auto& field=after.columns[index];
        newFields<<(field.originalName.isEmpty()?field.name:field.originalName);
    }
    if (oldFields!=newFields || before.primaryKeyName!=after.primaryKeyName) {
        const auto oldKey=primaryDefinition(before,k), newKey=primaryDefinition(after,k);
        if (before.node.tableProperties.value("interSystemsProtectedPrimaryKey").toBool())
            fail("对象标识或继承主键通过类定义管理。");
        for (const auto index:primaryKeyColumns(before))
            if (!before.columns[index].protectedReason.isEmpty()) fail("行标识或继承主键通过类定义管理。");
        if (!oldKey.isEmpty()) statements<<alter+"DROP PRIMARY KEY";
        if (!newKey.isEmpty()) statements<<alter+"ADD "+newKey;
    }
    for (const auto& old:before.objects) {
        const auto current=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& obj){
            return obj.kind==old.kind && obj.originalName==old.name;
        });
        if (current!=after.objects.cend() && *current==old) continue;
        if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
        if (old.kind==TableObjectKind::Index) statements<<"DROP INDEX "+identifier(old.name,k)+" ON TABLE "+name;
        else if (old.kind==TableObjectKind::ForeignKey)
            statements<<alter+"DROP FOREIGN KEY "+identifier(old.name,k);
        else fail("触发器请在源码编辑器中修改。");
    }
    for (const auto& object:after.objects) {
        if (before.objects.contains(object)) continue;
        if (object.kind==TableObjectKind::Index) statements<<objectDefinition(target,object,k);
        else statements<<alter+"ADD "+objectDefinition(target,object,k);
    }
    return statements;
}
SourceDefinition readInterSystemsView(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                     const Cancellation& cancel) {
    const auto table=readInterSystemsTable(db,profile,node,cancel,false);
    const auto views=query(db,"SELECT VIEW_DEFINITION,CHECK_OPTION,IS_UPDATABLE,QUERY_NAME FROM INFORMATION_SCHEMA.VIEWS "
        "WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",{table.node.schema,table.node.object},cancel,2,1024*1024);
    if (views.rows.size()!=1) fail("未确认唯一的 InterSystems 视图。");
    const auto row=views.rows.front();
    auto body=row.value(0).toString().trimmed();
    if (body.endsWith(';')) body.chop(1);
    if (body.isEmpty() || body.endsWith("...")) fail("数据库未返回完整视图定义。");
    const auto bytes=body.toUtf8();
    const auto tokens=sql::lex(bytes.toStdString(),scriptDialect(profile.driver));
    if (!tokens.diagnostics.empty()) fail("数据库返回的视图定义不完整。");
    QString list;
    if (body.startsWith('(')) {
        int depth=0;
        for (const auto& token:tokens.tokens) {
            if (token.kind!=sql::TokenKind::Symbol) continue;
            const auto value=bytes.mid(token.begin, token.end-token.begin);
            if (value=="(") ++depth;
            else if (value==")" && --depth==0) {
                auto rest=QString::fromUtf8(bytes.mid(token.end)).trimmed();
                if (rest.startsWith("SELECT",Qt::CaseInsensitive)) {
                    list=" "+QString::fromUtf8(bytes.left(token.end));
                    body=rest;
                }
                break;
            }
        }
    }
    const auto check=row.value(1).toString().toUpper();
    static const QRegularExpression options(R"(\bWITH\s+(?:(?:LOCAL|CASCADED)\s+)?CHECK\s+OPTION\s*\z|\bWITH\s+READ\s+ONLY\s*\z)",
        QRegularExpression::CaseInsensitiveOption);
    if (!options.match(body).hasMatch()) {
        if (check=="CASCADED" || check=="LOCAL") body+=" WITH "+check+" CHECK OPTION";
        else if (row.value(2).toString()=="NO") body+=" WITH READ ONLY";
    }
    SourceDefinition result;
    result.node=table.node; result.exists=true;
    result.sql="CREATE VIEW "+interSystemsRelationName(table.node,profile.driver)+list+" AS\n"+body+";";
    if (!row.value(3).toString().isEmpty() || !table.node.tableProperties.value("interSystemsDdlAllowed").toBool()) {
        result.creationContext["readOnlyDefinition"]=true;
        result.creationContext["readOnlyReason"]="此视图由类查询或部署类投影，请在所属类中维护。";
    }
    return result;
}
} // namespace quesail
