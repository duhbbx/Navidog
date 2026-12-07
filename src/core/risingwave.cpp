#include "quesail/risingwave.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/background_tasks.hpp"
#include "table_design_internal.hpp"

#include <QRegularExpression>
#include <QSaveFile>
#include <QMap>
#include <QSet>
#include <QUrl>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto driver=DatabaseKind::RisingWave;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QString name(const QString& value) {
    if (value.trimmed().isEmpty() || value.contains(QChar::Null) || value.toUtf8().size()>63)
        fail("RisingWave 对象名须在 1 至 63 字节内。");
    return quoteIdentifier(value,driver);
}

QString literal(QString value) {
    if (value.contains(QChar::Null)) fail("RisingWave SQL 文本不能含空字符。");
    return "'"+value.replace("'","''")+"'";
}

QueryResult read(Database& db,const QString& sql,const Cancellation& cancel,int rows=4096,
                 int cellBytes=65536) {
    if (cancel->load()) fail("RisingWave 操作已停止。");
    auto result=db.execute(sql,{rows,16*1024*1024,cellBytes},cancel);
    if (result.cancelled || cancel->load()) fail("RisingWave 操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

void requireComplete(const QueryResult& result) {
    if (result.truncated || result.cellTruncated) fail("RisingWave 目录超过完整读取上限。");
}

bool flag(const QVariant& value) {
    const auto text=value.toString().toLower();
    return text=="t" || text=="true" || text=="1";
}

QString relationType(const QString& kind) {
    if (kind=="materializedView") return "materialized view";
    if (kind=="streamSource") return "source";
    if (kind=="streamSink") return "sink";
    if (kind=="table" || kind=="view" || kind=="index") return kind;
    fail("请选择 RisingWave 的关系对象。");
}

QString kindForRelation(const QString& type) {
    if (type=="materialized view") return "materializedView";
    if (type=="source") return "streamSource";
    if (type=="sink") return "streamSink";
    return type=="system table" ? QString("view") : type;
}

QString selectRelations() {
    return " FROM rw_catalog.rw_relations r JOIN rw_catalog.rw_schemas s ON s.id=r.schema_id";
}

QString relationWhere(const CatalogNode& node) {
    return " WHERE s.name="+literal(node.schema)+" AND r.name="+literal(node.object)+
        " AND r.relation_type IN ("+literal(relationType(node.kind))+
        (node.kind=="view" && isSystemCatalogNode(driver,node) ? ",'system table')" : ")");
}

QString identifierList(const QStringList& columns) {
    QStringList result;
    for (const auto& column : columns) result<<name(column);
    return result.join(", ");
}

QStringList primary(const TableDefinition& table) {
    QMap<int,QString> keys;
    for (const auto& column : table.columns) {
        if (column.primaryKey<=0) continue;
        if (keys.contains(column.primaryKey)) fail("RisingWave 主键序号重复。");
        keys[column.primaryKey]=column.name;
    }
    return keys.values();
}

QString scalarType(QString input) {
    input=input.simplified().toUpper();
    static const QRegularExpression type(
        R"(\A(?:BOOL(?:EAN)?|SMALLINT|INT(?:EGER)?|BIGINT|INT[248]|REAL|FLOAT[48]?|DOUBLE(?: PRECISION)?|(?:DECIMAL|NUMERIC)(?:\([0-9]{1,3}(?:,\s*[0-9]{1,3})?\))?|(?:VARCHAR|CHARACTER VARYING|CHAR)(?:\([0-9]{1,7}\))?|TEXT|DATE|TIME|TIMESTAMP(?: WITH(?:OUT)? TIME ZONE)?|TIMESTAMPTZ|INTERVAL|BYTEA|JSONB)(?:\[\])*\z)");
    if (!type.match(input).hasMatch()) fail("可视化表设计支持常用标量与数组。其他类型可使用 SQL。");
    return input;
}

QString expression(const QString& input) {
    const auto bytes=input.trimmed().toUtf8();
    const auto parsed=sql::lex(bytes.toStdString(),scriptDialect(driver));
    if (bytes.contains('\0') || bytes.size()>16384 || parsed.tokens.empty() || !parsed.diagnostics.empty())
        fail("请输入完整的 RisingWave 字段表达式。");
    int depth=0;
    for (const auto& token : parsed.tokens) {
        const auto text=bytes.mid(token.begin,token.end-token.begin);
        if (text=="(" || text=="[") ++depth;
        else if (text==")" || text=="]") --depth;
        if (depth<0 || text==";" || text=="?" || text=="$" ||
            (text=="," && depth==0) || token.kind==sql::TokenKind::Comment)
            fail("请输入单一的 RisingWave 字段表达式。");
    }
    if (depth!=0) fail("RisingWave 字段表达式括号未配对。");
    return QString::fromUtf8(bytes);
}

QString columnSql(const TableColumn& field,bool creating) {
    if (field.autoIncrement || !field.attributes.isEmpty() || !field.collation.isEmpty() ||
        (!creating && (!field.nullable || field.primaryKey || !field.generatedExpression.isEmpty())) ||
        (!field.defaultExpression.isEmpty() && !field.generatedExpression.isEmpty()))
        fail("请选择此 RisingWave 操作支持的字段属性。");
    auto sql=name(field.name)+" "+scalarType(field.type);
    if (!field.nullable) sql+=" NOT NULL";
    if (!field.defaultExpression.isEmpty()) sql+=" DEFAULT ("+expression(field.defaultExpression)+")";
    if (!field.generatedExpression.isEmpty()) sql+=" AS ("+expression(field.generatedExpression)+")";
    return sql;
}

QStringList arrayIndexes(const QVariant& value) {
    auto array=value.toString();
    if (!array.startsWith('{') || !array.endsWith('}')) fail("RisingWave 序号目录格式无效。");
    return array.mid(1,array.size()-2).split(',',Qt::SkipEmptyParts);
}

QHash<QString,QString> functionTypes(Database& db,const Cancellation& cancel) {
    const auto rows=read(db,"SELECT oid::text,typname FROM pg_catalog.pg_type",cancel);
    requireComplete(rows);
    QHash<QString,QString> types;
    for (const auto& row : rows.rows) types.insert(row.value(0).toString(),row.value(1).toString());
    return types;
}

QStringList functionArguments(const QVariant& typeIds,const QHash<QString,QString>& types) {
    QStringList arguments;
    for (const auto& oid : arrayIndexes(typeIds)) {
        auto type=types.value(oid);
        if (type.startsWith('_')) type=type.mid(1)+"[]";
        arguments<<type;
    }
    return arguments;
}

QStringList fieldsAt(const QVariant& value,const QHash<int,QString>& fields) {
    QStringList result;
    for (const auto& index : arrayIndexes(value)) {
        const auto field=fields.value(index.toInt());
        if (field.isEmpty()) return {};
        result<<field;
    }
    return result;
}
}

QString risingWaveDefinitionSql(const CatalogNode& node) {
    auto predicate=relationWhere(node);
    if (!node.key.isEmpty()) predicate+=" AND r.id::text="+literal(node.key);
    return "SELECT r.definition"+selectRelations()+predicate;
}

CatalogResult loadRisingWaveCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& input,
                                    const Cancellation& cancel) {
    CatalogResult result;
    auto add=[&](QString kind,const QString& label,bool expandable=true) -> CatalogNode& {
        auto node=input;
        node.kind=std::move(kind);
        node.name=label;
        node.key.clear();
        node.detail.clear();
        node.comment.clear();
        node.tableProperties.clear();
        node.expandable=expandable;
        result.nodes<<std::move(node);
        return result.nodes.last();
    };
    try {
        if (input.kind=="connection" || input.kind=="database") {
            const auto listing=input.kind=="connection" ?
                read(db,"SELECT name,id::text FROM rw_catalog.rw_databases ORDER BY name",cancel) :
                read(db,"SELECT name,id::text FROM rw_catalog.rw_schemas ORDER BY name",cancel);
            result.truncated=listing.truncated || listing.cellTruncated;
            for (const auto& row : listing.rows) {
                const auto label=row.value(0).toString();
                if (label.isEmpty()) continue;
                auto& node=add(input.kind=="connection" ? "database" : "schema",label);
                node.database=input.kind=="connection" ? label : input.database;
                node.schema=input.kind=="database" ? label : QString{};
                node.object.clear();
                node.key=row.value(1).toString();
            }
        } else if (input.kind=="schema") {
            for (const auto& pair : {std::pair{"tables","表"}, {"views","视图"},
                                     {"materializedViews","物化视图"}, {"functions","函数"},
                                     {"streamSources","Sources"}, {"streamSinks","Sinks"}})
                add(pair.first,pair.second);
        } else if (input.kind=="table" || input.kind=="view" || input.kind=="materializedView" ||
                   input.kind=="streamSource" || input.kind=="streamSink") {
            add("columns","字段");
            if (input.kind=="table" || input.kind=="materializedView") {
                add("primaryKeys","主键");
                add("indexes","索引");
            }
        } else if (input.kind=="columns" || input.kind=="primaryKeys" || input.kind=="indexes") {
            auto parent=input;
            parent.kind=input.tableProperties.value("risingWaveParentKind","table").toString();
            const auto table=readRisingWaveTable(db,profile,parent,cancel,input.kind=="indexes");
            if (input.kind=="columns") {
                for (const auto& field : table.columns) {
                    auto& node=add("column",field.name,false);
                    node.detail=field.type;
                    node.comment=field.comment;
                    node.key=table.node.key;
                }
            } else if (input.kind=="primaryKeys") {
                if (!table.primaryKeyName.isEmpty())
                    add("primaryKey",table.primaryKeyName,false).detail=primary(table).join(", ");
            } else {
                for (const auto& item : table.objects) {
                    auto& node=add("index",item.name,false);
                    node.detail=item.columns.join(", ");
                }
            }
        } else if (input.kind=="functions") {
            const auto listing=read(db,"SELECT f.name,f.id::text,f.arg_type_ids::text "
                "FROM rw_catalog.rw_functions f JOIN rw_catalog.rw_schemas s ON f.schema_id=s.id "
                "WHERE s.name="+literal(input.schema)+" ORDER BY f.name,f.id",cancel);
            result.truncated=listing.truncated || listing.cellTruncated;
            if (!listing.rows.isEmpty()) {
                const auto types=functionTypes(db,cancel);
                for (const auto& row : listing.rows) {
                    auto& node=add("function",row.value(0).toString(),false);
                    node.object=node.name;
                    node.key=row.value(1).toString();
                    const auto arguments=functionArguments(row.value(2),types);
                    node.detail=arguments.join(", ");
                    node.tableProperties["risingWaveArgs"]=arguments;
                }
            }
        } else {
            const QHash<QString,QString> folders{{"tables","table"},{"views","view"},{"materializedViews","materialized view"},
                {"streamSources","source"},{"streamSinks","sink"}};
            const auto type=folders.value(input.kind);
            if (type.isEmpty()) return result;
            const auto listing=read(db,"SELECT r.name,r.id::text,r.relation_type"+selectRelations()+
                " WHERE s.name="+literal(input.schema)+" AND r.relation_type IN ("+literal(type)+
                (type=="view" && isSystemCatalogNode(driver,input) ? ",'system table')" : ")")+" ORDER BY r.name,r.id",cancel);
            result.truncated=listing.truncated || listing.cellTruncated;
            for (const auto& row : listing.rows) {
                auto& node=add(kindForRelation(row.value(2).toString()),row.value(0).toString());
                node.object=node.name;
                node.key=row.value(1).toString();
            }
        }
        if (!input.object.isEmpty()) {
            for (auto& node : result.nodes) {
                if (node.kind=="columns" || node.kind=="primaryKeys" || node.kind=="indexes") {
                    node.tableProperties["risingWaveParentKind"]=input.kind;
                    node.key=input.key;
                }
            }
        }
    } catch (const std::exception& error) {
        result.cancelled=cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(error.what());
        result.nodes.clear();
    }
    return result;
}

TableDefinition readRisingWaveTable(Database& db,const ConnectionProfile& profile,const CatalogNode& input,
                                  const Cancellation& cancel,bool details) {
    const auto catalog=read(db,"SELECT r.id::text,r.definition,"+
        QString(input.kind=="table" ? "t.append_only" : "FALSE")+selectRelations()+
        (input.kind=="table" ? " JOIN rw_catalog.rw_tables t ON t.id=r.id" : "")+relationWhere(input),cancel,2,1048576);
    requireComplete(catalog);
    const auto identity=catalog.rows.value(0).value(0).toString();
    if (catalog.rows.size()!=1 || !identity.toUInt() || (!input.key.isEmpty() && input.key!=identity))
        fail("RisingWave 对象身份已变化，请刷新目录。");
    TableDefinition table;
    table.node=input;
    table.node.database=input.database.isEmpty() ? profile.database : input.database;
    table.node.key=identity;
    if (input.kind=="table") table.node.tableProperties["risingWaveAppendOnly"]=flag(catalog.rows[0].value(2));
    table.rawSql=catalog.rows[0].value(1).toString();
    table.exists=true;
    table.detailsLoaded=details;
    const auto fields=read(db,"SELECT c.name,c.data_type,c.is_nullable,c.position,ic.column_default,"
        "c.generation_expression,d.description "
        "FROM rw_catalog.rw_columns c LEFT JOIN information_schema.columns ic ON ic.table_schema="+literal(input.schema)+
        " AND ic.table_name="+literal(input.object)+" AND ic.column_name=c.name "
        "LEFT JOIN pg_catalog.pg_description d ON d.objoid=c.relation_id AND d.objsubid=c.position "
        "WHERE NOT c.is_hidden AND c.relation_id="+identity+" ORDER BY c.position",cancel);
    requireComplete(fields);
    if (fields.rows.isEmpty()) fail("RisingWave 未返回可见字段。");
    QHash<int,QString> positions;
    for (const auto& row : fields.rows) {
        TableColumn field;
        field.name=field.originalName=row.value(0).toString();
        field.type=row.value(1).toString();
        field.nullable=flag(row.value(2));
        field.defaultExpression=row.value(4).toString();
        field.generatedExpression=row.value(5).toString();
        field.comment=row.value(6).toString();
        if (field.name.isEmpty() || field.type.isEmpty()) fail("RisingWave 字段目录不完整。");
        try { scalarType(field.type); }
        catch (const std::exception&) { field.protectedReason="请通过原生 SQL 写入此字段类型。"; }
        positions.insert(row.value(3).toInt(),field.name);
        table.columns<<std::move(field);
    }
    if (input.kind=="table" || input.kind=="materializedView") {
        const auto keys=read(db,"SELECT conname,conkey::text FROM pg_catalog.pg_constraint WHERE contype='p' AND conrelid="+identity,cancel,2);
        requireComplete(keys);
        if (keys.rows.size()>1) fail("RisingWave 主键目录发生变化。");
        if (!keys.rows.isEmpty()) {
            const auto names=fieldsAt(keys.rows.front().value(1),positions);
            if (!names.isEmpty()) {
                table.primaryKeyName=keys.rows.front().value(0).toString();
                for (auto& field : table.columns) field.primaryKey=names.indexOf(field.name)+1;
            }
        }
    }
    if (!details) return table;
    if (input.kind=="table" || input.kind=="materializedView") {
        const auto indexes=read(db,"SELECT name,key_columns::text,include_columns::text,definition "
            "FROM rw_catalog.rw_indexes WHERE primary_table_id="+identity+" ORDER BY name",cancel,4096,1048576);
        requireComplete(indexes);
        for (const auto& row : indexes.rows) {
            TableObject index;
            index.name=index.originalName=row.value(0).toString();
            index.columns=fieldsAt(row.value(1),positions);
            index.sql=row.value(3).toString();
            static const QRegularExpression special(R"(\b(USING|INCLUDE|DISTRIBUTED\s+BY|WITH|DESC|NULLS)\b)",
                                                      QRegularExpression::CaseInsensitiveOption);
            if (index.columns.isEmpty() || special.match(index.sql).hasMatch())
                index.protectedReason="此索引使用高级选项，可在 SQL 中修改。";
            table.objects<<std::move(index);
        }
    }
    const auto comment=read(db,"SELECT description FROM pg_catalog.pg_description WHERE objoid="+identity+" AND objsubid=0",cancel,1);
    requireComplete(comment);
    table.comment=comment.rows.value(0).value(0).toString();
    return table;
}

MetadataSnapshot collectRisingWaveMetadata(Database& db,const ConnectionProfile& profile,const QString& schema,
                                           const Cancellation& cancel,bool searchOnly) {
    MetadataSnapshot result;
    result.driver=driver;
    result.profileId=profile.id;
    result.identity=metadataIdentity(profile);
    result.database=profile.database;
    result.schema=schema;
    result.key=metadataKey(profile,profile.database,schema);
    result.serverVersion=db.serverVersion();
    if (!schema.isEmpty()) result.searchPath<<schema;
    result.searchPath<<"public";
    const auto schemaFilter=schema.isEmpty() ? QString{} : " AND s.name="+literal(schema);
    const auto append=[&](const QString& kind,const QString& scope,const QString& label,const QString& key) -> MetadataObject& {
        MetadataObject item;
        item.kind=kind;
        item.schema=scope;
        item.database=profile.database;
        item.name=label;
        item.key=key;
        result.objects<<std::move(item);
        return result.objects.last();
    };
    const auto schemas=read(db,"SELECT s.name,s.id::text FROM rw_catalog.rw_schemas s WHERE TRUE"+
        schemaFilter+" ORDER BY s.name",cancel);
    if (schema.isEmpty()) append("database",{},profile.database,profile.database);
    for (const auto& row : schemas.rows) append("schema",row.value(0).toString(),row.value(0).toString(),row.value(1).toString());
    const auto relations=read(db,"SELECT r.id::text,s.name,r.name,r.relation_type,d.description"+selectRelations()+
        " LEFT JOIN pg_catalog.pg_description d ON d.objoid=r.id AND d.objsubid=0"+
        " WHERE r.relation_type IN ('table','view','materialized view','source','sink','index','system table')"+
        schemaFilter+" ORDER BY s.name,r.name,r.id",cancel,12000,65536);
    QHash<QString,int> relationIndexes;
    for (const auto& row : relations.rows) {
        const auto type=row.value(3).toString();
        auto& item=append(kindForRelation(type),row.value(1).toString(),row.value(2).toString(),row.value(0).toString());
        if (type!="index") relationIndexes.insert(item.key,result.objects.size()-1);
        item.comments=row.value(4).toString();
    }
    const auto fields=read(db,"SELECT c.relation_id::text,c.name,c.data_type,c.position,"
        "d.description FROM rw_catalog.rw_columns c "
        "JOIN rw_catalog.rw_relations r ON r.id=c.relation_id JOIN rw_catalog.rw_schemas s ON s.id=r.schema_id "
        "LEFT JOIN pg_catalog.pg_description d ON d.objoid=c.relation_id AND d.objsubid=c.position "
        "WHERE NOT c.is_hidden AND r.relation_type IN ('table','view','materialized view','source','sink','system table')"+
        schemaFilter+" ORDER BY c.relation_id,c.position",cancel,50000);
    for (const auto& row : fields.rows) {
        const auto position=relationIndexes.value(row.value(0).toString(),-1);
        if (position>=0) {
            MetadataColumn field{row.value(1).toString(),row.value(2).toString(),{},row.value(3).toInt()};
            field.comments=row.value(4).toString();
            result.objects[position].columns<<std::move(field);
        }
    }
    const auto functions=read(db,"SELECT f.id::text,s.name,f.name,f.language,f.arg_type_ids::text "
        "FROM rw_catalog.rw_functions f JOIN rw_catalog.rw_schemas s ON s.id=f.schema_id "
        "WHERE TRUE"+schemaFilter+" ORDER BY s.name,f.name,f.id",cancel);
    for (const auto& row : functions.rows) {
        auto& item=append("function",row.value(1).toString(),row.value(2).toString(),row.value(0).toString());
        item.type=row.value(3).toString();
        item.minArgs=item.maxArgs=arrayIndexes(row.value(4)).size();
    }
    const auto indexes=read(db,"SELECT i.id::text,r.name FROM rw_catalog.rw_indexes i "
        "JOIN rw_catalog.rw_relations r ON r.id=i.primary_table_id "
        "JOIN rw_catalog.rw_schemas s ON s.id=i.schema_id WHERE TRUE"+schemaFilter+" ORDER BY i.id",cancel,12000);
    QHash<QString,QString> parents;
    for (const auto& row : indexes.rows) parents.insert(row.value(0).toString(),row.value(1).toString());
    for (auto& item : result.objects)
        if (item.kind=="index") item.packageName=parents.value(item.key);
    result.tablesComplete=!(schemas.truncated || relations.truncated || relations.cellTruncated);
    result.columnsComplete=result.tablesComplete && !fields.truncated && !fields.cellTruncated;
    result.routinesComplete=!functions.truncated && !functions.cellTruncated;
    result.commentsRead=true;
    result.commentsComplete=result.columnsComplete;
    result.definitionsRead=searchOnly;
    result.definitionsComplete=false;
    if (!result.tablesComplete || !result.columnsComplete || !result.routinesComplete)
        result.objectWarning="RisingWave 目录达到读取上限。";
    result.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    result.verified=true;
    return result;
}

QStringList risingWaveTableChanges(const ConnectionProfile&,const TableDefinition& before,const TableDefinition& after) {
    if (after.node.kind!="table" || after.node.schema.isEmpty() || isSystemCatalogNode(driver,after.node) ||
        (before.exists && (before.node.schema!=after.node.schema || before.node.object!=after.node.object ||
                           before.node.database!=after.node.database)))
        fail("请选择 RisingWave 用户 Schema 下的普通表。");
    const auto table=name(after.node.schema)+"."+name(after.node.object);
    const auto alter="ALTER TABLE "+table+" ";
    QStringList ddl;
    QSet<QString> used;
    for (const auto& field : after.columns) {
        name(field.name);
        if (used.contains(field.name)) fail("RisingWave 字段名重复。");
        used.insert(field.name);
    }
    if (used.isEmpty()) fail("请至少添加一个字段。");
    if (!before.exists) {
        QStringList fields;
        for (const auto& field : after.columns) fields<<columnSql(field,true);
        const auto keys=primary(after);
        if (!keys.isEmpty()) fields<<"PRIMARY KEY ("+identifierList(keys)+")";
        ddl<<"CREATE TABLE "+table+" (\n  "+fields.join(",\n  ")+"\n)";
    } else {
        if (primary(before)!=primary(after)) fail("RisingWave 只允许在建表时指定主键。");
        for (const auto& field : before.columns) {
            if (!std::any_of(after.columns.cbegin(),after.columns.cend(),[&](const auto& next) {
                    return next.originalName==field.name;
                }))
                ddl<<alter+"DROP COLUMN "+name(field.name);
        }
        for (const auto& field : after.columns) {
            if (field.originalName.isEmpty()) {
                ddl<<alter+"ADD COLUMN "+columnSql(field,false);
                continue;
            }
            const auto previous=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& old) {
                return old.name==field.originalName;
            });
            if (previous==before.columns.cend() || field.name!=previous->name)
                fail("RisingWave 表设计不支持重命名已有字段。");
            auto unchanged=*previous;
            unchanged.type=field.type;
            unchanged.comment=field.comment;
            if (unchanged!=field) fail("RisingWave 修改已有字段仅支持引擎允许的结构体类型变更与注释。");
            if (field.type!=previous->type) {
                const auto type=field.type.trimmed();
                const auto tokens=design::tokens(type,driver);
                if (!type.startsWith("STRUCT<",Qt::CaseInsensitive) || !type.endsWith('>') ||
                    !previous->type.startsWith("STRUCT<",Qt::CaseInsensitive) ||
                    std::any_of(tokens.cbegin(),tokens.cend(),[](const auto& token) {
                        return token.kind==sql::TokenKind::Comment || token.kind==sql::TokenKind::String ||
                            (token.kind==sql::TokenKind::Symbol && !QString("<>,()[]").contains(token.text));
                    }))
                    fail("RisingWave 仅支持修改已有 STRUCT 字段的类型。");
                ddl<<alter+"ALTER COLUMN "+name(field.name)+" TYPE "+type;
            }
        }
    }
    for (const auto& index : before.objects)
        if (!after.objects.contains(index)) {
            if (!index.protectedReason.isEmpty()) fail(index.protectedReason);
            ddl<<"DROP INDEX "+name(after.node.schema)+"."+name(index.name);
        }
    for (const auto& index : after.objects) {
        if (before.objects.contains(index)) continue;
        if (index.kind!=TableObjectKind::Index || index.unique || index.constraint || index.columns.isEmpty() ||
            !index.expression.isEmpty() || !index.predicate.isEmpty() || !index.protectedReason.isEmpty() ||
            (!index.method.isEmpty() && index.method.compare("BTREE",Qt::CaseInsensitive)!=0))
            fail("可视化设计仅支持 RisingWave 普通字段索引。");
        if (!std::all_of(index.columns.cbegin(),index.columns.cend(),[&](const auto& field){return used.contains(field);}))
            fail("RisingWave 索引字段不在目标表中。");
        ddl<<"CREATE INDEX "+name(index.name)+" ON "+table+" ("+identifierList(index.columns)+")";
    }
    if (before.comment!=after.comment)
        ddl<<"COMMENT ON TABLE "+table+" IS "+(after.comment.isEmpty() ? QString("NULL") : literal(after.comment));
    for (const auto& field : after.columns) {
        const auto previous=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& old) {
            return old.name==field.originalName;
        });
        if ((previous==before.columns.cend() ? QString{} : previous->comment)!=field.comment)
            ddl<<"COMMENT ON COLUMN "+table+"."+name(field.name)+" IS "+(field.comment.isEmpty() ? QString("NULL") : literal(field.comment));
    }
    return ddl;
}

namespace {
bool scalarField(const TableColumn& field) {
    return field.protectedReason.isEmpty() && !field.type.trimmed().endsWith("[]") &&
        !field.type.startsWith("JSON",Qt::CaseInsensitive);
}

QString keyPredicate(const TableDefinition& table,const QVector<QVariant>& values,QVector<QVariant>& bindings) {
    QStringList clauses;
    for (const auto i : primaryKeyColumns(table)) {
        const auto& value=values[i];
        if (!value.isValid() || value.isNull()) fail("RisingWave 主键值不能为空。");
        clauses<<name(table.columns[i].name)+"="+bindDataColumn(bindings,value,driver,table.columns[i]);
    }
    if (clauses.isEmpty()) fail("编辑现有记录需要完整的 RisingWave 主键。");
    return "("+clauses.join(" AND ")+")";
}
}

bool canInsertRisingWaveRows(const ConnectionProfile& profile,const TableDefinition& table) {
    return !profile.readOnly && !profile.http.enabled && table.node.kind=="table" && table.node.key.toUInt() &&
        !table.columns.isEmpty() && !isSystemCatalogNode(driver,table.node) &&
        std::all_of(table.columns.cbegin(),table.columns.cend(),scalarField);
}

bool canChangeRisingWaveRows(const ConnectionProfile& profile,const TableDefinition& table) {
    return canInsertRisingWaveRows(profile,table) && !table.node.tableProperties.value("risingWaveAppendOnly").toBool() &&
        !primaryKeyColumns(table).isEmpty();
}

DataCommitResult writeRisingWaveRows(Database& db,const ConnectionProfile& profile,const TableDefinition& snapshot,
                                    const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult result;
    bool attempted=false;
    try {
        const auto table=readRisingWaveTable(db,profile,snapshot.node,cancel,false);
        if (!canInsertRisingWaveRows(profile,table) || table.rawSql!=snapshot.rawSql || table.columns!=snapshot.columns)
            fail("RisingWave 表结构或写入能力已变化，请刷新。");
        QVector<DataRowChange> pending;
        for (const auto& change : changes) if (change.state!=DataRowState::Clean) pending<<change;
        if (pending.isEmpty()) return result;
        const auto state=pending.front().state;
        if (pending.size()>25 || (pending.size()>1 && state!=DataRowState::Deleted) ||
            !std::all_of(pending.cbegin(),pending.cend(),[&](const auto& row) {return row.state==state;}))
            fail("每次提交可新增一行、修改一行或删除最多 25 行。");
        if (state!=DataRowState::Inserted && !canChangeRisingWaveRows(profile,table))
            fail("仅可更新或删除具有显式主键的可写非追加表。");
        const auto relation=name(table.node.schema)+"."+name(table.node.object);
        QVector<QVariant> bindings;
        QString statement;
        const auto first=pending.front();
        if (state==DataRowState::Inserted) {
            if (first.values.size()!=table.columns.size()) fail("RisingWave 新增行字段数量无效。");
            QStringList fields,values;
            for (int i=0;i<table.columns.size();++i) {
                const auto& field=table.columns[i];
                if (!field.generatedExpression.isEmpty() || (!first.touched.contains(i) && !field.defaultExpression.isEmpty()) ||
                    first.defaulted.contains(i)) continue;
                if (!field.nullable && (!first.values[i].isValid() || first.values[i].isNull()))
                    fail("必填字段缺少值："+field.name);
                fields<<name(field.name);
                values<<bindDataColumn(bindings,first.values[i],driver,field);
            }
            if (fields.isEmpty()) fail("请至少填写一个 RisingWave 字段。");
            statement="INSERT INTO "+relation+" ("+fields.join(", ")+") VALUES ("+values.join(", ")+")";
        } else {
            for (const auto& row : pending)
                if (row.original.size()!=table.columns.size()) fail("请重新读取完整的 RisingWave 原记录。");
            QStringList assignments;
            if (state==DataRowState::Modified) {
                if (first.values.size()!=table.columns.size()) fail("RisingWave 修改行字段数量无效。");
                for (int i=0;i<table.columns.size();++i) {
                    if (!first.touched.contains(i)) continue;
                    const auto& field=table.columns[i];
                    if (field.primaryKey || !field.generatedExpression.isEmpty())
                        fail("RisingWave 主键和生成字段由引擎管理。");
                    if (first.defaulted.contains(i) && field.defaultExpression.isEmpty())
                        fail("RisingWave 字段没有默认表达式。");
                    assignments<<name(field.name)+"="+(first.defaulted.contains(i) ? expression(field.defaultExpression) :
                        bindDataColumn(bindings,first.values[i],driver,field));
                }
                if (assignments.isEmpty()) return result;
            }
            QStringList originalRows;
            for (const auto& row : pending) {
                QStringList match{keyPredicate(table,row.original,bindings)};
                for (int i=0;i<table.columns.size();++i) {
                    const auto& field=table.columns[i];
                    if (field.primaryKey) continue;
                    const auto& value=row.original[i];
                    match<<name(field.name)+(value.isNull() ? " IS NULL" :
                        " IS NOT DISTINCT FROM "+bindDataColumn(bindings,value,driver,field));
                }
                originalRows<<"("+match.join(" AND ")+")";
            }
            statement=state==DataRowState::Modified ? "UPDATE "+relation+" SET "+assignments.join(", ") :
                "DELETE FROM "+relation;
            statement+=" WHERE "+originalRows.join(" OR ");
        }
        auto returnField=primary(table).value(0,table.columns.front().name);
        statement+=" RETURNING "+name(returnField);
        read(db,"SET RW_IMPLICIT_FLUSH = true",cancel,1);
        if (cancel->load()) fail("RisingWave 提交已停止。");
        attempted=true;
        const auto response=db.executeBound(statement,bindings,{26,256*1024,16384},cancel);
        if (response.cancelled || cancel->load()) fail("提交已停止。请刷新核对服务器状态。");
        if (!response.error.isEmpty()) fail(response.error);
        requireComplete(response);
        const auto count=response.rows.size();
        if (state==DataRowState::Deleted) result.deleted=count;
        else if (state==DataRowState::Modified) result.updated=count;
        else result.inserted=count;
        if (count!=pending.size())
            result.error=QString("服务器确认 %1 行已修改。其余记录可能已经变化，请刷新。").arg(count);
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.commitUnknown=attempted;
    }
    return result;
}

QString risingWaveSourceTemplate(const CatalogNode& node) {
    const auto qualified=name(node.schema)+"."+name(node.object);
    if (node.kind=="function")
        return "CREATE FUNCTION "+qualified+"(value integer) RETURNS integer LANGUAGE javascript AS $$\n"
            "return value;\n$$;";
    if (node.kind=="streamSource")
        return "CREATE SOURCE "+qualified+" (value integer) WITH (connector = 'datagen') FORMAT PLAIN ENCODE JSON;";
    if (node.kind=="streamSink")
        return "CREATE SINK "+qualified+" AS SELECT 1 AS value WITH (connector = 'blackhole');";
    return "CREATE "+relationType(node.kind).toUpper()+" "+qualified+" AS\nSELECT 1 AS value;";
}

QString risingWaveSourceDrop(const CatalogNode& node,bool cascade) {
    auto sql="DROP "+(node.kind=="function" ? QString("FUNCTION") : relationType(node.kind).toUpper())+
        " "+name(node.schema)+"."+name(node.object);
    if (node.kind=="function") {
        if (!node.key.toUInt() || !node.tableProperties.contains("risingWaveArgs"))
            fail("请从 RisingWave 目录重新读取函数签名。");
        const auto signature=node.tableProperties.value("risingWaveArgs").toStringList();
        QStringList types;
        for (const auto& type : signature) types<<scalarType(type);
        sql+="("+types.join(", ")+")";
    }
    return sql+(cascade ? " CASCADE" : "");
}

SourceDefinition readRisingWaveSource(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    SourceDefinition source;
    source.node=node;
    source.exists=true;
    if (node.kind=="function") {
        const auto row=read(db,"SELECT f.id::text,f.language,f.link,f.arg_type_ids::text,f.return_type_id::text "
            "FROM rw_catalog.rw_functions f JOIN rw_catalog.rw_schemas s ON s.id=f.schema_id "
            "WHERE s.name="+literal(node.schema)+" AND f.name="+literal(node.object)+
            (node.key.isEmpty() ? QString{} : " AND f.id::text="+literal(node.key)),cancel,2);
        requireComplete(row);
        if (row.rows.size()!=1 || !row.rows.front().value(0).toString().toUInt())
            fail("RisingWave 函数重载需要精确目录身份。");
        const auto value=row.rows.front();
        source.node.key=value.value(0).toString();
        const auto types=functionTypes(db,cancel);
        auto arguments=functionArguments(value.value(3),types);
        for (int i=0; i<arguments.size(); ++i) {
            auto& type=arguments[i];
            type=scalarType(type).toLower();
            CatalogNode param;
            param.kind="parameter";
            param.name="arg_"+QString::number(i+1);
            param.detail=type;
            param.expandable=false;
            source.parameters<<std::move(param);
        }
        source.node.tableProperties["risingWaveArgs"]=arguments;
        source.node.detail=arguments.join(", ");
        source.sql="-- "+name(node.schema)+"."+name(node.object)+"("+source.node.detail+") RETURNS "+
            types.value(value.value(4).toString())+"\n-- Language: "+value.value(1).toString();
        const auto endpoint=QUrl(value.value(2).toString(),QUrl::StrictMode);
        if (endpoint.isValid() && !endpoint.scheme().isEmpty() && !endpoint.host().isEmpty()) {
            QUrl origin;
            origin.setScheme(endpoint.scheme());
            origin.setHost(endpoint.host());
            origin.setPort(endpoint.port());
            source.sql+="\n-- Deployment: "+origin.toString(QUrl::FullyEncoded);
        }
        source.creationContext["readOnlyDefinition"]=true;
        source.creationContext["readOnlyReason"]="RisingWave 目录提供函数签名。可打开部署 SQL 查看完整源码并核对重载。";
        return source;
    }
    const auto row=read(db,"SELECT r.id::text,r.definition"+selectRelations()+relationWhere(node),cancel,2,1048576);
    requireComplete(row);
    source.node.key=row.rows.value(0).value(0).toString();
    source.sql=row.rows.value(0).value(1).toString();
    if (row.rows.size()!=1 || source.sql.trimmed().isEmpty() ||
        (!node.key.isEmpty() && source.node.key!=node.key))
        fail("RisingWave 对象定义已变化或不可见。");
    if (node.kind=="streamSink") {
        source.creationContext["readOnlyDefinition"]=true;
        source.creationContext["readOnlyReason"]="修改已保存的流式输出请在 SQL 工作区使用原生 ALTER 或 REPLACE SINK。";
    }
    return source;
}

namespace {
QString replaceSourceName(const QString& statement,const CatalogNode& node,const QString& replacement,bool retarget=false) {
    const auto bytes=statement.trimmed().toUtf8();
    const auto dialect=scriptDialect(driver);
    const auto parsed=sql::lex(bytes.toStdString(),dialect);
    if (bytes.contains('\0') || bytes.size()>1024*1024 || !parsed.diagnostics.empty() ||
        sql::splitStatements(bytes.toStdString(),dialect).size()!=1)
        fail("请输入一条完整的 RisingWave CREATE 定义。");
    QVector<sql::Token> tokens;
    for (const auto& token : parsed.tokens)
        if (token.kind!=sql::TokenKind::Comment) tokens<<token;
    const auto word=[&](int index) {
        if (index>=tokens.size()) return QString{};
        const auto& token=tokens[index];
        return QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin));
    };
    const auto type=(node.kind=="function" ? QString("function") : relationType(node.kind)).split(' ');
    if (word(0).compare("CREATE",Qt::CaseInsensitive)!=0) fail("请输入 CREATE 对象定义。");
    int position=1;
    for (const auto& part : type)
        if (word(position++).compare(part,Qt::CaseInsensitive)!=0) fail("RisingWave 定义对象类型与当前编辑器不一致。");
    const bool guarded=word(position).compare("IF",Qt::CaseInsensitive)==0;
    const auto prefixEnd=guarded ? tokens[position].begin : 0;
    if (guarded) {
        if (word(position+1).compare("NOT",Qt::CaseInsensitive)!=0 ||
            word(position+2).compare("EXISTS",Qt::CaseInsensitive)!=0)
            fail("RisingWave CREATE 定义不完整。");
        position+=3;
    }
    const auto decoded=[&](int at) {
        if (at>=tokens.size() || (tokens[at].kind!=sql::TokenKind::Word && tokens[at].kind!=sql::TokenKind::Identifier))
            fail("RisingWave 定义缺少对象名称。");
        const auto value=word(at);
        return value.startsWith('"') ? QString(value.mid(1,value.size()-2)).replace("\"\"","\"") : value.toLower();
    };
    const auto begin=position;
    auto target=decoded(position);
    if (word(position+1)==".") {
        if (target!=node.schema) fail("RisingWave 定义的 Schema 与当前对象不一致。");
        position+=2;
        target=decoded(position);
    }
    if ((!retarget && target!=node.object) || word(position+1)==".") fail("RisingWave 定义名称与当前对象不一致。");
    return QString::fromUtf8(bytes.left(guarded ? prefixEnd : tokens[begin].begin))+name(node.schema)+"."+name(replacement)+
        QString::fromUtf8(bytes.mid(tokens[position].end));
}
}

QString rewriteRisingWaveSource(const CatalogNode& node,const QString& sql) {
    return replaceSourceName(sql,node,node.object,true);
}

QString risingWaveQualifiedDefinition(const CatalogNode& node,const QString& sql,const QString& replacement) {
    return replaceSourceName(sql,node,replacement);
}

QString risingWaveDeploymentDefinition(const SourceDefinition& source,const QString& statement) {
    if (!source.exists || source.node.kind!="function" || !source.node.key.toUInt() ||
        !source.node.tableProperties.contains("risingWaveArgs"))
        fail("请先选择并读取 RisingWave 函数。");
    const auto qualified=replaceSourceName(statement,source.node,source.node.object);
    const auto tokens=design::tokens(qualified,driver);
    const auto token=[&](qsizetype index) { return tokens.value(index).text; };
    if (token(5)!="(") fail("部署 SQL 缺少完整参数列表。");
    const auto typeKey=[](QString type) {
        type=type.simplified().toUpper();
        type.remove(QRegularExpression(R"(\(\s*\d+(?:\s*,\s*\d+)?\s*\))"));
        type.replace(" [","[").replace("[ ", "[").replace(" ]","]");
        const auto at=type.indexOf('[');
        const auto base=at<0 ? type : type.left(at);
        static const QHash<QString,QString> aliases{
            {"SMALLINT","INT2"},{"INT","INT4"},{"INTEGER","INT4"},{"BIGINT","INT8"},
            {"BOOL","BOOLEAN"},{"REAL","FLOAT4"},{"DOUBLE","FLOAT8"},{"DOUBLE PRECISION","FLOAT8"},
            {"DECIMAL","NUMERIC"},{"CHARACTER VARYING","VARCHAR"},{"TEXT","VARCHAR"},
            {"TIMESTAMP WITHOUT TIME ZONE","TIMESTAMP"},{"TIMESTAMP WITH TIME ZONE","TIMESTAMPTZ"}
        };
        return aliases.value(base,base)+(at<0 ? QString{} : type.mid(at));
    };
    const auto types=source.node.tableProperties.value("risingWaveArgs").toStringList();
    int depth=0;
    qsizetype start=6, argument=0;
    bool closed=false;
    for (qsizetype i=start;i<tokens.size();++i) {
        if (token(i)=="(") ++depth;
        else if (token(i)==")" && depth>0) { --depth; continue; }
        if (depth || (token(i)!="," && token(i)!=")")) continue;
        if (i!=start) {
            if (argument>=types.size()) fail("部署 SQL 的参数与目录签名不一致。");
            const auto expected=typeKey(types[argument++]);
            const auto signature=[&](qsizetype from) {
                QStringList parts;
                for (;from<i;++from) parts<<token(from);
                return typeKey(parts.join(' '));
            };
            if (signature(start)!=expected &&
                (start+1==i || (tokens[start].kind!=sql::TokenKind::Word &&
                 tokens[start].kind!=sql::TokenKind::Identifier) || signature(start+1)!=expected))
                fail("部署 SQL 的参数与目录签名不一致。");
        } else if (token(i)=="," || argument>0) fail("部署 SQL 参数列表不完整。");
        start=i+1;
        if (token(i)==")") { closed=true; break; }
    }
    if (!closed || argument!=types.size()) fail("部署 SQL 的参数与目录签名不一致。");
    return statement;
}

QString risingWaveIndexDefinition(const QString& sql,const CatalogNode& source,const CatalogNode& destination,
                                  const QString& indexName) {
    const auto tokens=design::tokens(sql,driver);
    if (tokens.size()<7 || tokens[0].text.compare("CREATE",Qt::CaseInsensitive)!=0 ||
        tokens[1].text.compare("INDEX",Qt::CaseInsensitive)!=0)
        fail("RisingWave 索引没有完整的原生定义。");
    int on=3;
    if (tokens[3].text==".") on+=2;
    if (on+2>=tokens.size() || tokens[on].text.compare("ON",Qt::CaseInsensitive)!=0)
        fail("RisingWave 索引缺少所属表。");
    auto table=on+1;
    if (table+2<tokens.size() && tokens[table+1].text==".") {
        if (design::unquote(tokens[table].text)!=source.schema) fail("RisingWave 索引 Schema 与源表不一致。");
        table+=2;
    }
    if (design::unquote(tokens[table].text)!=source.object) fail("RisingWave 索引与源表不一致。");
    return "CREATE INDEX "+name(indexName)+" ON "+name(destination.schema)+"."+name(destination.object)+
        design::slice(sql,tokens[table].end,sql.toUtf8().size());
}

QString exportRisingWaveSchema(const ConnectionProfile& profile,const CatalogNode& schema,const QString& path,
                               const TaskContext& task) {
    try {
        if (schema.kind!="schema" || isSystemCatalogNode(driver,schema) || path.isEmpty())
            fail("请选择 RisingWave 用户 Schema 与目标 SQL 文件。");
        auto target=scopeDatabase(profile,schema);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        const auto relations=read(*db,"SELECT r.id::text,r.name,r.relation_type,r.definition"+selectRelations()+
            " WHERE s.name="+literal(schema.schema)+
            " AND r.relation_type IN ('table','source','view','materialized view','index','sink') ORDER BY r.id",
            task.cancel,4000,1048576);
        requireComplete(relations);
        const auto valid=read(*db,"SELECT id FROM rw_catalog.rw_schemas WHERE name="+literal(schema.schema),task.cancel,2);
        if (valid.rows.size()!=1) fail("RisingWave Schema 已变化，请刷新。");
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        auto write=[&](const QString& text) {
            if (task.cancel->load()) fail("导出已停止。");
            const auto bytes=text.toUtf8();
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        };
        write("-- RisingWave schema definitions in catalog creation order.\n"
              "-- Supply user-defined functions, secrets, connections and external dependencies before replay.\n"
              "CREATE SCHEMA IF NOT EXISTS "+name(schema.schema)+";\nSET search_path TO "+name(schema.schema)+", public;\n\n");
        int written=0;
        for (const auto& row : relations.rows) {
            auto statement=row.value(3).toString().trimmed();
            if (statement.isEmpty()) fail("RisingWave 未返回完整对象定义。");
            if (!statement.endsWith(';')) statement+=';';
            write(statement+"\n\n");
            if (task.report) task.report({++written,relations.rows.size(),TaskUnit::Rows,"正在导出 RisingWave 对象定义"});
        }
        if (task.cancel->load()) fail("导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

SourceDesignResult applyRisingWaveSource(const ConnectionProfile& profile,const SourceDefinition& before,
                                        const CatalogNode& node,const QString& sql,bool remove,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    QString temporary;
    bool created=false,swapAttempted=false,attempted=false;
    std::unique_ptr<Database> db;
    try {
        if (profile.readOnly || profile.http.enabled || isSystemCatalogNode(driver,node))
            fail("请选择可写连接下的 RisingWave 用户对象。");
        if (before.exists && (before.node.kind!=node.kind || before.node.schema!=node.schema ||
                             before.node.database!=node.database || before.node.object!=node.object))
            fail("RisingWave 编辑对象身份已变化。");
        if (before.exists && !remove && node.kind=="function") fail("当前 RisingWave 引擎不支持替换函数定义。");
        if (before.exists && !remove && node.kind=="streamSink")
            fail("修改现有 Sink 请通过原生 ALTER 或 REPLACE SINK 命令。");
        auto scoped=scopeDatabase(profile,node);
        scoped.advanced.initialSql.clear();
        db=connectDatabase(scoped);
        if (before.exists) {
            const auto live=readRisingWaveSource(*db,before.node,cancel);
            if (live.node.key!=before.node.key || live.sql!=before.sql) fail("RisingWave 对象已变化，请重新读取。");
        }
        if (remove) {
            if (!before.exists) fail("RisingWave 对象尚未保存。");
            attempted=true;
            read(*db,risingWaveSourceDrop(before.node),cancel,1);
            result.applied=result.deleted=true;
            return result;
        }
        if (!before.exists) {
            attempted=true;
            read(*db,replaceSourceName(sql,node,node.object),cancel,1);
        } else {
            // Replacement uses a server-side swap. Existing dependents and
            // explicit grants are tied to the original object identity.
            const auto identity=before.node.key;
            if (!identity.toUInt()) fail("请重新读取 RisingWave 对象标识。");
            const auto dependencySql="SELECT objid FROM rw_catalog.rw_depend WHERE refobjid="+identity+" LIMIT 1";
            const auto grantSql="SELECT array_length(r.acl,1)"+selectRelations()+relationWhere(node);
            const auto dependencies=read(*db,dependencySql,cancel,1);
            const auto grants=read(*db,grantSql,cancel,2);
            requireComplete(grants);
            if (!dependencies.rows.isEmpty() || grants.rows.size()!=1 || grants.rows.front().value(0).toInt()>1)
                fail("此对象有依赖或授权，请在 SQL 工作区编排迁移。");
            temporary="quesail_"+QUuid::createUuid().toString(QUuid::Id128);
            auto staged=node;
            staged.object=temporary;
            staged.key.clear();
            const auto statement=replaceSourceName(sql,node,temporary);
            attempted=true;
            read(*db,statement,cancel,1);
            created=true;
            const auto live=readRisingWaveSource(*db,before.node,cancel);
            const auto recheckedGrants=read(*db,grantSql,cancel,2);
            requireComplete(recheckedGrants);
            if (live.sql!=before.sql || !read(*db,dependencySql,cancel,1).rows.isEmpty() ||
                recheckedGrants.rows!=grants.rows)
                fail("RisingWave 原对象、依赖或授权在准备替换期间已变化。");
            swapAttempted=true;
            read(*db,"ALTER "+relationType(node.kind).toUpper()+" "+name(node.schema)+"."+name(node.object)+
                " SWAP WITH "+name(node.schema)+"."+name(temporary),cancel,1);
            read(*db,risingWaveSourceDrop(staged),cancel,1);
        }
        result.applied=true;
        try {
            auto target=node;
            target.key.clear();
            result.definition=readRisingWaveSource(*db,target,cancel);
        } catch (const std::exception& error) {
            result.refreshError=QString::fromUtf8(error.what());
        }
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.partial=swapAttempted || (attempted && result.cancelled);
        if (created && !swapAttempted && !result.cancelled) {
            try {
                auto staged=node;
                staged.object=temporary;
                read(*db,risingWaveSourceDrop(staged),cancel,1);
            } catch (const std::exception&) { result.partial=true; }
        }
        if (result.partial && !temporary.isEmpty())
            result.warning="请检查临时对象 "+temporary+" 和目标对象的当前状态。";
    }
    return result;
}
}
