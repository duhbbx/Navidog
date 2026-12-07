#include "navidog/materialize.hpp"
#include "navidog/background_tasks.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/database_tools.hpp"
#include "table_design_internal.hpp"

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QUuid>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto driver=DatabaseKind::Materialize;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString ident(const QString& value) {
    if (value.trimmed().isEmpty() || value.contains(QChar::Null) || value.toUtf8().size()>255)
        fail("请输入有效的 Materialize 标识符。");
    return quoteIdentifier(value,driver);
}

QString lit(QString value) {
    if (value.contains(QChar::Null)) fail("Materialize SQL 文本包含空字符。");
    return "'"+value.replace("'","''")+"'";
}

QueryResult read(Database& db,const QString& sql,const Cancellation& cancel,int maxRows=4096,
                 int maxCellBytes=65536,bool complete=true) {
    if (cancel->load()) fail("Materialize 操作已停止。");
    auto result=db.execute(sql,{maxRows,32*1024*1024,maxCellBytes},cancel);
    if (result.cancelled || cancel->load()) fail("Materialize 操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (complete && (result.truncated || result.cellTruncated)) fail("Materialize 目录超出完整读取上限。");
    return result;
}

bool flag(const QVariant& v) {
    const auto value=v.toString().toLower();
    return value=="true" || value=="t" || value=="1";
}

QString nativeType(const QString& kind) {
    if (kind=="materializedView") return "materialized-view";
    if (kind=="streamSource") return "source";
    if (kind=="streamSink") return "sink";
    if (kind=="table" || kind=="view" || kind=="index" || kind=="type" || kind=="connection" || kind=="secret")
        return kind;
    fail("请选择 Materialize 关系对象。");
}

QString appKind(const QString& type) {
    if (type=="materialized-view") return "materializedView";
    if (type=="source") return "streamSource";
    if (type=="sink") return "streamSink";
    if (type=="function") return "builtin";
    return type;
}

QString keyword(const QString& kind) { return QString(nativeType(kind)).replace('-',' ').toUpper(); }

QString catalogTable(const QString& kind) {
    if (kind=="materializedView") return "mz_materialized_views";
    if (kind=="streamSource") return "mz_sources";
    if (kind=="streamSink") return "mz_sinks";
    if (kind=="table") return "mz_tables";
    if (kind=="view") return "mz_views";
    if (kind=="index") return "mz_indexes";
    if (kind=="type") return "mz_types";
    if (kind=="connection") return "mz_connections";
    fail("此 Materialize 对象没有可读取的定义。");
}

QString fromSchemas() {
    return " FROM mz_catalog.mz_schemas s LEFT JOIN mz_catalog.mz_databases d ON d.id=s.database_id";
}

QString databaseWhere(const QString& database) {
    return database.isEmpty() ? "d.name=current_database()" : "d.name="+lit(database);
}

QString inDatabase(const CatalogNode& node) { return "("+databaseWhere(node.database)+" OR s.database_id IS NULL)"; }

QString relationWhere(const CatalogNode& node) {
    return " WHERE "+inDatabase(node)+" AND s.name="+lit(node.schema)+" AND o.name="+lit(node.object);
}

QString fromObjects() {
    return " FROM mz_catalog.mz_objects o JOIN mz_catalog.mz_schemas s ON s.id=o.schema_id"
        " LEFT JOIN mz_catalog.mz_databases d ON d.id=s.database_id";
}

QString definitionQuery(const CatalogNode& node,bool redacted) {
    const auto catalog=node.kind=="index" ?
        QString(" FROM mz_catalog.mz_objects o JOIN mz_catalog.mz_indexes i ON i.id=o.id") :
        " FROM mz_catalog."+catalogTable(node.kind)+" o";
    const auto qualifier=node.kind=="index" ? "i." : "o.";
    return QString("SELECT o.id,")+qualifier+(redacted ? "redacted_create_sql" : "create_sql")+catalog+
        " JOIN mz_catalog.mz_schemas s ON s.id=o.schema_id"
        " LEFT JOIN mz_catalog.mz_databases d ON d.id=s.database_id"+relationWhere(node)+
        (node.key.isEmpty() ? QString{} : " AND o.id="+lit(node.key));
}

QStringList names(const QStringList& list) {
    QStringList quoted;
    for (const auto& value : list) quoted<<ident(value);
    return quoted;
}

QVector<design::Token> statementTokens(const QString& sql) {
    const auto text=sql.trimmed();
    if (text.isEmpty() || text.contains(QChar::Null) || text.toUtf8().size()>1024*1024 ||
        sql::splitStatements(text.toUtf8().toStdString(),scriptDialect(driver)).size()!=1)
        fail("请输入一条完整的 Materialize SQL。");
    auto tokens=design::tokens(text,driver);
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& t) {
        return t.kind==sql::TokenKind::Comment;
    }),tokens.end());
    return tokens;
}

bool word(const QVector<design::Token>& tokens,int index,const QString& expected) {
    return index<tokens.size() && tokens[index].kind==sql::TokenKind::Word &&
        tokens[index].text.compare(expected,Qt::CaseInsensitive)==0;
}

struct ParsedName { QStringList parts; int next=0; };
ParsedName parseName(const QVector<design::Token>& tokens,int start) {
    ParsedName name;
    for (int i=start; i<tokens.size() && name.parts.size()<3; i+=2) {
        const auto& token=tokens[i];
        if (token.kind!=sql::TokenKind::Word && token.kind!=sql::TokenKind::Identifier) break;
        name.parts<<(token.kind==sql::TokenKind::Word ? token.text.toLower() : design::unquote(token.text));
        name.next=i+1;
        if (i+1==tokens.size() || tokens[i+1].text!=".") return name;
    }
    fail("Materialize 定义缺少有效的限定对象名称。");
}

void verifyName(const ParsedName& parsed,const CatalogNode& node,bool rename) {
    if ((!rename && parsed.parts.last()!=node.object) ||
        (parsed.parts.size()>=2 && parsed.parts[parsed.parts.size()-2]!=node.schema) ||
        (parsed.parts.size()==3 && parsed.parts.front()!=node.database))
        fail("Materialize 定义的限定名称与当前对象不一致。");
}

QString createSuffix(const CatalogNode& node,const QString& sql,bool rename=false) {
    const auto definition=sql.trimmed();
    const auto tokens=statementTokens(definition);
    if (!word(tokens,0,"CREATE")) fail("请输入 Materialize CREATE 定义。");
    int i=1;
    if (node.kind=="view" && word(tokens,i,"OR") && word(tokens,i+1,"REPLACE")) i+=2;
    if (node.kind=="materializedView" && word(tokens,i,"REPLACEMENT"))
        fail("请编辑原物化视图定义，再由操作流程创建替换对象。");
    for (const auto& component : keyword(node.kind).split(' '))
        if (!word(tokens,i++,component)) fail("Materialize 定义对象类型与编辑器不一致。");
    if (word(tokens,i,"IF") && word(tokens,i+1,"NOT") && word(tokens,i+2,"EXISTS")) i+=3;
    const auto name=parseName(tokens,i);
    verifyName(name,node,rename);
    return design::slice(definition,tokens[name.next-1].end,definition.toUtf8().size());
}

QString scalarType(QString input) {
    input=input.simplified().toUpper();
    static const QRegularExpression known(
        R"(\A(?:BOOL(?:EAN)?|SMALLINT|INT(?:EGER)?|BIGINT|INT[248]|UINT[248]|REAL|FLOAT[48]?|DOUBLE PRECISION|(?:DECIMAL|NUMERIC)(?:\([0-9]{1,3}(?:,\s*[0-9]{1,3})?\))?|(?:VARCHAR|CHARACTER VARYING|CHAR|CHARACTER)(?:\([0-9]{1,7}\))?|TEXT|DATE|TIME|TIMESTAMP(?: WITH(?:OUT)? TIME ZONE)?|TIMESTAMPTZ|INTERVAL|BYTEA|UUID|JSONB)(?:\[\])*\z)");
    if (!known.match(input).hasMatch()) fail("此字段类型请通过 Materialize SQL 编辑。");
    return input;
}

QString expression(const QString& input) {
    const auto tokens=statementTokens(input);
    int depth=0;
    for (const auto& token : tokens) {
        if (token.text=="(" || token.text=="[") ++depth;
        else if (token.text==")" || token.text=="]") --depth;
        if (depth<0 || token.text==";" || token.text=="?" || (depth==0 && token.text==","))
            fail("请输入单一字段表达式。");
    }
    if (tokens.isEmpty() || depth!=0) fail("请输入完整字段表达式。");
    return input.trimmed();
}

bool userTable(const CatalogNode& node,const QString& definition) {
    if (definition.isEmpty() || !node.key.startsWith('u')) return false;
    try {
        const auto body=createSuffix(node,definition).trimmed();
        if (!body.startsWith('(')) return false;
        const auto tokens=design::tokens(body,driver);
        int depth=0;
        for (int i=0; i<tokens.size();++i) {
            if (tokens[i].text=="(" || tokens[i].text=="[") ++depth;
            if (tokens[i].text==")" || tokens[i].text=="]") --depth;
            if (depth==0 && word(tokens,i,"FROM") && word(tokens,i+1,"SOURCE")) return false;
        }
        return true;
    } catch (const std::exception&) { return false; }
}

QString idPredicate(const QString& id) {
    if (id.isEmpty()) fail("Materialize 目录没有返回对象身份。");
    return lit(id);
}
}

QString materializeQualifiedName(const CatalogNode& node) {
    return (node.database.isEmpty() ? QString{} : ident(node.database)+".")+ident(node.schema)+"."+ident(node.object);
}

QString materializeDefinitionSql(const CatalogNode& node) {
    // Definitions exposed from the connection and secret catalogs must not leak credentials.
    return definitionQuery(node,node.kind=="connection" || node.kind=="streamSource" || node.kind=="streamSink");
}

bool materializeSourceKind(const QString& kind) {
    return isSourceRelation(kind) || kind=="streamSource" || kind=="streamSink";
}

CatalogResult loadMaterializeCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& input,
                                      const Cancellation& cancel) {
    CatalogResult result;
    auto add=[&](const QString& kind,const QString& name,bool expandable=true) -> CatalogNode& {
        auto node=input;
        node.kind=kind;
        node.name=name;
        node.expandable=expandable;
        node.key.clear();
        node.detail.clear();
        node.comment.clear();
        node.tableProperties.clear();
        result.nodes<<std::move(node);
        return result.nodes.last();
    };
    try {
        if (input.kind=="connection" || input.kind=="database") {
            const bool root=input.kind=="connection";
            const auto rows=read(db,root ? "SELECT name,id FROM mz_catalog.mz_databases ORDER BY name" :
                "SELECT s.name,s.id"+fromSchemas()+" WHERE "+inDatabase(input)+" ORDER BY s.name",cancel,4096,65536,false);
            result.truncated=rows.truncated || rows.cellTruncated;
            for (const auto& row : rows.rows) {
                const auto label=row.value(0).toString();
                auto& entry=add(root ? "database" : "schema",label);
                entry.key=row.value(1).toString();
                entry.object.clear();
                entry.database=root ? label : input.database;
                entry.schema=root ? QString{} : label;
            }
        } else if (input.kind=="schema") {
            for (const auto& item : {std::pair{"tables","表"},{"views","视图"},{"materializedViews","物化视图"},
                                    {"streamSources","Sources"},{"streamSinks","Sinks"}}) add(item.first,item.second);
            if (isSystemCatalogNode(driver,input)) add("builtins","内置函数");
        } else if (input.kind=="table" || isSourceRelation(input.kind) || input.kind=="streamSource") {
            add("columns","字段").tableProperties["materializeParentKind"]=input.kind;
            add("indexes","索引").tableProperties["materializeParentKind"]=input.kind;
        } else if (input.kind=="columns" || input.kind=="indexes") {
            auto parent=input;
            parent.kind=input.tableProperties.value("materializeParentKind","table").toString();
            parent.key.clear();
            const auto table=readMaterializeTable(db,profile,parent,cancel,input.kind=="indexes");
            if (input.kind=="columns") {
                for (const auto& field : table.columns) {
                    auto& node=add("column",field.name,false);
                    node.detail=field.type;
                    node.comment=field.comment;
                    node.key=table.node.key;
                    node.tableProperties["materializeParentKind"]=parent.kind;
                }
            } else for (const auto& ix : table.objects) {
                auto& node=add("index",ix.name,false);
                node.detail=ix.columns.isEmpty() ? ix.expression : ix.columns.join(", ");
                node.object=ix.name;
                const auto identity=read(db,"SELECT id FROM mz_catalog.mz_indexes WHERE on_id="+lit(table.node.key)+
                    " AND name="+lit(ix.name),cancel,2);
                if (identity.rows.size()!=1) fail("Materialize 索引身份已变化。");
                node.key=identity.rows.front().value(0).toString();
                node.tableProperties["materializeParentKind"]=parent.kind;
            }
        } else {
            static const QHash<QString,QString> folders{{"tables","table"},{"views","view"},{"materializedViews","materialized-view"},
                {"streamSources","source"},{"streamSinks","sink"},{"builtins","function"}};
            const auto type=folders.value(input.kind);
            if (type.isEmpty()) return result;
            const auto rows=read(db,"SELECT o.name,o.id,c.comment"+fromObjects()+
                " LEFT JOIN mz_internal.mz_comments c ON c.id=o.id AND c.object_sub_id IS NULL"
                " WHERE "+inDatabase(input)+" AND s.name="+lit(input.schema)+" AND o.type="+lit(type)+
                " ORDER BY o.name,o.id",cancel,12000,65536,false);
            result.truncated=rows.truncated || rows.cellTruncated;
            for (const auto& row : rows.rows) {
                auto& node=add(appKind(type),row.value(0).toString(),type!="sink" && type!="function");
                node.object=node.name;
                node.key=row.value(1).toString();
                node.comment=row.value(2).toString();
            }
        }
    } catch (const std::exception& e) {
        result.cancelled=cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(e.what());
    }
    return result;
}

TableDefinition readMaterializeTable(Database& db,const ConnectionProfile& profile,const CatalogNode& input,
                                        const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=input;
    if (table.node.database.isEmpty()) table.node.database=profile.database;
    const auto source=read(db,definitionQuery(table.node,false),cancel,2,1048576);
    if (source.rows.size()!=1) fail("Materialize 对象已变化或不可见。");
    table.node.key=source.rows.front().value(0).toString();
    table.rawSql=source.rows.front().value(1).toString();
    table.exists=true;
    table.detailsLoaded=details;
    table.node.tableProperties["materializeWritable"]=input.kind=="table" && userTable(table.node,table.rawSql);
    const auto key=idPredicate(table.node.key);
    const auto fields=read(db,"SELECT c.name,c.type,c.nullable,c.\"default\",c.position,cm.comment"
        " FROM mz_catalog.mz_columns c LEFT JOIN mz_internal.mz_comments cm ON cm.id=c.id"
        " AND cm.object_sub_id::bigint=c.position::bigint WHERE c.id="+key+" ORDER BY c.position",cancel);
    if (fields.rows.isEmpty()) fail("Materialize 对象没有可读字段。");
    QHash<int,QString> positions;
    for (const auto& row : fields.rows) {
        TableColumn field;
        field.originalName=field.name=row.value(0).toString();
        field.type=row.value(1).toString();
        field.nullable=flag(row.value(2));
        field.defaultExpression=row.value(3).toString();
        field.comment=row.value(5).toString();
        if (field.name.isEmpty() || field.type.isEmpty()) fail("Materialize 字段目录不完整。");
        try { scalarType(field.type); }
        catch (const std::exception&) { field.protectedReason="此字段类型使用原生 Materialize SQL。"; }
        positions.insert(row.value(4).toInt(),field.name);
        table.columns<<std::move(field);
    }
    const auto comment=read(db,"SELECT comment FROM mz_internal.mz_comments WHERE id="+key+
        " AND object_sub_id IS NULL",cancel,2);
    table.comment=comment.rows.value(0).value(0).toString();
    if (!details) return table;
    const auto indexes=read(db,"SELECT i.id,i.name,i.create_sql,k.on_position,k.on_expression"
        " FROM mz_catalog.mz_indexes i JOIN mz_catalog.mz_index_columns k ON k.index_id=i.id"
        " WHERE i.on_id="+key+" ORDER BY i.name,i.id,k.index_position",cancel,12000,1048576);
    QString current;
    for (const auto& row : indexes.rows) {
        if (current!=row.value(0).toString()) {
            current=row.value(0).toString();
            TableObject index;
            index.name=index.originalName=row.value(1).toString();
            index.sql=row.value(2).toString();
            index.method="ARRANGEMENT";
            const auto tokens=design::tokens(index.sql,driver);
            if (std::any_of(tokens.cbegin(),tokens.cend(),[](const auto& token) {
                    return token.kind==sql::TokenKind::Word &&
                        token.text.compare("WITH",Qt::CaseInsensitive)==0;
                })) index.protectedReason="带存储选项的索引请使用原生 Materialize SQL 修改。";
            table.objects<<std::move(index);
        }
        auto& index=table.objects.last();
        const auto field=positions.value(row.value(3).toInt());
        if (!field.isEmpty()) index.columns<<field;
        else {
            if (!index.expression.isEmpty()) index.expression+=", ";
            index.expression+=row.value(4).toString();
            index.protectedReason="表达式索引请通过原生 Materialize SQL 修改。";
        }
    }
    return table;
}

MetadataSnapshot collectMaterializeMetadata(Database& db,const ConnectionProfile& profile,const QString& schema,
                                             const Cancellation& cancel,bool searchOnly) {
    MetadataSnapshot snapshot;
    snapshot.driver=driver;
    snapshot.profileId=profile.id;
    snapshot.identity=metadataIdentity(profile);
    snapshot.database=profile.database;
    snapshot.schema=schema;
    snapshot.key=metadataKey(profile,profile.database,schema);
    snapshot.serverVersion=db.serverVersion();
    if (!schema.isEmpty()) snapshot.searchPath<<schema;
    if (schema!="public") snapshot.searchPath<<"public";
    const auto filter=schema.isEmpty() ? QString{} : " AND s.name="+lit(schema);
    CatalogNode scope;
    scope.database=profile.database;
    const auto scopeFilter=" WHERE "+inDatabase(scope)+filter;
    auto add=[&](const QString& kind,const QString& owner,const QString& name,const QString& id,const QString& comment) -> MetadataObject& {
        MetadataObject item;
        item.kind=kind;
        item.database=profile.database;
        item.schema=owner;
        item.name=name;
        item.key=id;
        item.comments=comment;
        snapshot.objects<<std::move(item);
        return snapshot.objects.last();
    };
    if (schema.isEmpty()) {
        const auto rows=read(db,"SELECT id,name FROM mz_catalog.mz_databases WHERE name=current_database()",cancel,2);
        if (rows.rows.size()==1) add("database",{},rows.rows.front().value(1).toString(),rows.rows.front().value(0).toString(),{});
    }
    const auto schemas=read(db,"SELECT s.name,s.id,c.comment"+fromSchemas()+
        " LEFT JOIN mz_internal.mz_comments c ON c.id=s.id AND c.object_sub_id IS NULL"+scopeFilter+
        " ORDER BY s.name",cancel,4096,65536,false);
    for (const auto& row : schemas.rows)
        add("schema",row.value(0).toString(),row.value(0).toString(),row.value(1).toString(),row.value(2).toString());
    const auto relations=read(db,"SELECT o.id,s.name,o.name,o.type,c.comment,base.name"+fromObjects()+
        " LEFT JOIN mz_internal.mz_comments c ON c.id=o.id AND c.object_sub_id IS NULL"
        " LEFT JOIN mz_catalog.mz_indexes i ON i.id=o.id LEFT JOIN mz_catalog.mz_objects base ON base.id=i.on_id"+
        scopeFilter+" AND o.type IN ('table','view','materialized-view','source','sink','index','function')"
        " ORDER BY s.name,o.name,o.id",cancel,20000,65536,false);
    QHash<QString,int> relationIndexes;
    for (const auto& row : relations.rows) {
        auto& item=add(appKind(row.value(3).toString()),row.value(1).toString(),row.value(2).toString(),
            row.value(0).toString(),row.value(4).toString());
        if (item.kind=="index") item.packageName=row.value(5).toString();
        else if (item.kind!="builtin") relationIndexes.insert(item.key,snapshot.objects.size()-1);
    }
    const auto fields=read(db,"SELECT c.id,c.name,c.type,c.position,cm.comment"+fromObjects()+
        " JOIN mz_catalog.mz_columns c ON c.id=o.id LEFT JOIN mz_internal.mz_comments cm ON cm.id=c.id"
        " AND cm.object_sub_id::bigint=c.position::bigint"+scopeFilter+
        " ORDER BY c.id,c.position",cancel,50000,65536,false);
    for (const auto& row : fields.rows) {
        const auto index=relationIndexes.value(row.value(0).toString(),-1);
        if (index<0) continue;
        MetadataColumn field{row.value(1).toString(),row.value(2).toString(),{},row.value(3).toInt()};
        field.comments=row.value(4).toString();
        snapshot.objects[index].columns<<std::move(field);
    }
    snapshot.tablesComplete=!schemas.truncated && !relations.truncated && !schemas.cellTruncated && !relations.cellTruncated;
    snapshot.columnsComplete=snapshot.tablesComplete && !fields.truncated && !fields.cellTruncated;
    snapshot.commentsRead=true;
    snapshot.commentsComplete=snapshot.columnsComplete;
    snapshot.definitionsRead=searchOnly;
    snapshot.definitionsComplete=searchOnly;
    snapshot.routinesComplete=snapshot.tablesComplete;
    if (!snapshot.columnsComplete) snapshot.objectWarning="Materialize 目录达到读取上限。";
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    snapshot.verified=true;
    return snapshot;
}

QStringList materializeTableChanges(const ConnectionProfile& profile,const TableDefinition& before,
                                    const TableDefinition& after) {
    if (profile.readOnly || profile.http.enabled || after.node.kind!="table" || isSystemCatalogNode(driver,after.node))
        fail("请选择可写 Materialize 用户表。");
    const auto relation=materializeQualifiedName(after.node);
    const bool creating=!before.exists;
    if (!creating && (before.node.database!=after.node.database || before.node.schema!=after.node.schema ||
        before.node.object!=after.node.object || before.columns.size()!=after.columns.size()))
        fail("Materialize 已有表的列定义固定，可编辑注释或索引。");
    if (after.columns.isEmpty() || !after.primaryKeyName.isEmpty() || !after.engine.isEmpty() ||
        !after.charset.isEmpty() || !after.collation.isEmpty() || !after.rowFormat.isEmpty() ||
        !after.tablespace.isEmpty() || after.strict || after.withoutRowid)
        fail("Materialize 表需要有效字段，且不接受外部引擎、主键或表空间选项。");
    QStringList statements,columns,comments;
    QSet<QString> known;
    for (int i=0;i<after.columns.size();++i) {
        const auto& field=after.columns[i];
        const auto name=ident(field.name);
        if (known.contains(field.name)) fail("表中有重复的字段名称。");
        known.insert(field.name);
        if (creating) {
            if (field.primaryKey || field.autoIncrement || !field.generatedExpression.isEmpty() ||
                !field.attributes.isEmpty() || !field.collation.isEmpty())
                fail("Materialize 普通表字段只支持基本类型、NULL 约束和默认表达式。");
            auto column=name+" "+scalarType(field.type);
            if (!field.nullable) column+=" NOT NULL";
            if (!field.defaultExpression.isEmpty()) column+=" DEFAULT "+expression(field.defaultExpression);
            columns<<column;
        } else {
            auto original=before.columns[i];
            original.comment=field.comment;
            if (original!=field) fail("Materialize 不支持直接增删或修改已有表字段定义。");
        }
        if ((creating ? QString{} : before.columns[i].comment)!=field.comment)
            comments<<"COMMENT ON COLUMN "+relation+"."+name+" IS "+(field.comment.isEmpty() ? "NULL" : lit(field.comment));
    }
    if (creating) statements<<"CREATE TABLE "+relation+" ("+columns.join(", ")+")";
    if (before.comment!=after.comment)
        statements<<"COMMENT ON TABLE "+relation+" IS "+(after.comment.isEmpty() ? "NULL" : lit(after.comment));
    statements<<comments;
    for (const auto& old : before.objects) {
        if (after.objects.contains(old)) continue;
        const auto edited=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& candidate) {
            return candidate.originalName==old.name;
        });
        if (edited!=after.objects.cend()) {
            auto renamed=old;
            renamed.name=edited->name;
            if (renamed==*edited) {
                auto index=after.node;
                index.kind="index";
                index.object=old.name;
                statements<<materializeObjectSql(index,false,edited->name);
                continue;
            }
        }
        auto index=after.node;
        index.kind="index";
        index.object=old.name;
        statements<<materializeObjectSql(index,true);
    }
    QSet<QString> indexes;
    for (const auto& index : after.objects) {
        if (indexes.contains(index.name)) fail("索引名称重复。");
        indexes.insert(index.name);
        if (before.objects.contains(index)) continue;
        auto original=index;
        original.name=index.originalName;
        if (!index.originalName.isEmpty() && before.objects.contains(original)) continue;
        if (index.kind!=TableObjectKind::Index || index.columns.isEmpty() || index.unique || index.constraint ||
            !index.expression.isEmpty() || !index.predicate.isEmpty() || !index.protectedReason.isEmpty() ||
            !index.comment.isEmpty() || !index.tablespace.isEmpty() ||
            (!index.method.isEmpty() && index.method.compare("ARRANGEMENT",Qt::CaseInsensitive)!=0 &&
                index.method.compare("BTREE",Qt::CaseInsensitive)!=0))
            fail("Materialize 表设计支持普通字段 Arrangement 索引。");
        for (const auto& field : index.columns)
            if (!known.contains(field)) fail("索引字段不在当前表中。");
        statements<<"CREATE INDEX "+ident(index.name)+" ON "+relation+" ("+names(index.columns).join(", ")+")";
    }
    return statements;
}

QString materializeCopyTableSql(const CatalogNode& source,const QString& sql,const CatalogNode& destination) {
    if (!userTable(source,sql)) fail("来源同步表无法复制为可写表。");
    return "CREATE TABLE "+materializeQualifiedName(destination)+createSuffix(source,sql);
}

QString materializeCopyIndexSql(const CatalogNode& source,const QString& sql,const CatalogNode& destination,
                                const QString& index) {
    const auto tokens=statementTokens(sql);
    if (!word(tokens,0,"CREATE") || !word(tokens,1,"INDEX")) fail("索引缺少原生 Materialize 定义。");
    const auto old=parseName(tokens,2);
    auto at=old.next;
    QString cluster;
    if (word(tokens,at,"IN") && word(tokens,at+1,"CLUSTER")) {
        const auto parsed=parseName(tokens,at+2);
        if (parsed.parts.size()!=1) fail("Materialize 索引集群路径无效。");
        cluster=" IN CLUSTER "+ident(parsed.parts.front());
        at=parsed.next;
    }
    if (!word(tokens,at,"ON")) fail("Materialize 索引缺少所属关系。");
    const auto parent=parseName(tokens,at+1);
    verifyName(parent,source,false);
    return "CREATE INDEX "+ident(index)+cluster+" ON "+materializeQualifiedName(destination)+
        design::slice(sql.trimmed(),tokens[parent.next-1].end,sql.trimmed().toUtf8().size());
}

bool canWriteMaterializeTable(const ConnectionProfile& profile,const TableDefinition& table) {
    return !profile.readOnly && !profile.http.enabled && table.node.kind=="table" && table.node.key.startsWith('u') &&
        table.node.tableProperties.value("materializeWritable").toBool() && !isSystemCatalogNode(driver,table.node);
}

bool canEditMaterializeRows(const ConnectionProfile& profile,const TableDefinition& table) {
    return canWriteMaterializeTable(profile,table) && !table.columns.isEmpty() &&
        std::all_of(table.columns.cbegin(),table.columns.cend(),[](const auto& field) {
            return field.protectedReason.isEmpty() && !field.type.endsWith("[]") &&
                !field.type.startsWith("json",Qt::CaseInsensitive);
        });
}

DataCommitResult writeMaterializeRows(Database& db,const ConnectionProfile& profile,const TableDefinition& snapshot,
                                      const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult result;
    bool attempted=false;
    try {
        const auto table=readMaterializeTable(db,profile,snapshot.node,cancel,false);
        if (!canEditMaterializeRows(profile,table) || table.rawSql!=snapshot.rawSql || table.columns!=snapshot.columns)
            fail("Materialize 表结构或写入能力已变化，请刷新。");
        QVector<DataRowChange> pending;
        for (const auto& row : changes)
            if (row.state!=DataRowState::Clean) pending<<row;
        if (pending.isEmpty()) return result;
        const auto& first=pending.front();
        if (pending.size()>25 || (pending.size()>1 && first.state!=DataRowState::Deleted) ||
            !std::all_of(pending.cbegin(),pending.cend(),[&](const auto& row){return row.state==first.state;}))
            fail("每次提交可新增一行、修改一行或删除最多 25 行。");
        const auto relation=materializeQualifiedName(table.node);
        QVector<QVariant> bindings;
        QString sql;
        if (first.state==DataRowState::Inserted) {
            if (first.values.size()!=table.columns.size()) fail("新增记录的字段数量无效。");
            QStringList columns,values;
            for (int i=0;i<table.columns.size();++i) {
                const auto& field=table.columns[i];
                if (first.defaulted.contains(i) || (!first.touched.contains(i) && !field.defaultExpression.isEmpty())) continue;
                if (!field.nullable && first.values[i].isNull()) fail("必填字段缺少值："+field.name);
                columns<<ident(field.name);
                values<<bindDataColumn(bindings,first.values[i],driver,field);
            }
            sql="INSERT INTO "+relation+(columns.isEmpty() ? " DEFAULT VALUES" :
                " ("+columns.join(", ")+") VALUES ("+values.join(", ")+")");
        } else {
            if (first.state==DataRowState::Modified) {
                if (first.values.size()!=table.columns.size()) fail("修改记录的字段数量无效。");
                QStringList assignments;
                for (int i=0;i<table.columns.size();++i) {
                    if (!first.touched.contains(i)) continue;
                    const auto& field=table.columns[i];
                    if (first.defaulted.contains(i) && field.defaultExpression.isEmpty() && !field.nullable)
                        fail("必填字段没有默认表达式："+field.name);
                    const auto value=first.defaulted.contains(i) ?
                        (field.defaultExpression.isEmpty() ? QString("NULL") : expression(field.defaultExpression)) :
                        bindDataColumn(bindings,first.values[i],driver,field);
                    assignments<<ident(field.name)+"="+value;
                }
                if (assignments.isEmpty()) return result;
                sql="UPDATE "+relation+" SET "+assignments.join(", ");
            } else {
                sql="DELETE FROM "+relation;
            }
            QStringList predicates,exactlyOne;
            QVector<QVector<QVariant>> originals;
            for (const auto& row : pending) {
                if (row.original.size()!=table.columns.size() || originals.contains(row.original))
                    fail("选中的记录包含重复值或缺少完整原值。");
                originals<<row.original;
                QStringList equal;
                for (int i=0;i<table.columns.size();++i) {
                    const auto& field=table.columns[i];
                    const auto& value=row.original[i];
                    equal<<ident(field.name)+(value.isNull() ? " IS NULL" :
                        " IS NOT DISTINCT FROM "+bindDataColumn(bindings,value,driver,field));
                }
                const auto predicate=equal.join(" AND ");
                predicates<<"("+predicate+")";
                exactlyOne<<"(SELECT count(*) FROM "+relation+" WHERE "+predicate+")=1";
            }
            // Normal Materialize tables have no enforced key. The guard runs in the
            // same statement and refuses ambiguous updates/deletes, including all of a batch.
            sql+=" WHERE ("+predicates.join(" OR ")+") AND "+exactlyOne.join(" AND ");
        }
        if (cancel->load()) fail("Materialize 提交已停止。");
        attempted=true;
        const auto written=db.executeBound(sql,bindings,{1,8192,1024},cancel);
        if (written.cancelled || cancel->load()) fail("提交已停止，请刷新核对服务器状态。");
        if (!written.error.isEmpty()) fail(written.error);
        if (first.state==DataRowState::Inserted) result.inserted=written.affectedRows;
        else if (first.state==DataRowState::Modified) result.updated=written.affectedRows;
        else result.deleted=written.affectedRows;
        if (written.affectedRows!=pending.size())
            result.error="提交未匹配预期行数。请刷新，原记录可能已变化或存在重复。";
    } catch (const std::exception& e) {
        result.error=QString::fromUtf8(e.what());
        result.cancelled=cancel->load();
        result.commitUnknown=attempted;
    }
    return result;
}

QString materializeSourceTemplate(const CatalogNode& node) {
    const auto name=materializeQualifiedName(node);
    if (node.kind=="streamSource") return "CREATE SOURCE "+name+" FROM LOAD GENERATOR COUNTER;";
    if (node.kind=="streamSink")
        return "CREATE SINK "+name+"\nFROM source_relation\n"
            "INTO KAFKA CONNECTION kafka_connection (TOPIC 'navidog_topic')\nFORMAT JSON ENVELOPE DEBEZIUM;";
    return "CREATE "+keyword(node.kind)+" "+name+" AS\nSELECT 1 AS value;";
}

QString rewriteMaterializeSource(const CatalogNode& node,const QString& definition) {
    return "CREATE "+keyword(node.kind)+" "+materializeQualifiedName(node)+createSuffix(node,definition,true);
}

SourceDefinition readMaterializeSource(Database& db,const CatalogNode& requested,const Cancellation& cancel) {
    const auto definition=read(db,materializeDefinitionSql(requested),cancel,2,1048576);
    if (definition.rows.size()!=1 || definition.rows.front().value(1).toString().trimmed().isEmpty())
        fail("Materialize 对象定义已变化或不可见。");
    SourceDefinition result;
    result.node=requested;
    result.node.key=definition.rows.front().value(0).toString();
    result.exists=true;
    result.sql=definition.rows.front().value(1).toString();
    if (!isSourceRelation(requested.kind)) {
        result.creationContext["readOnlyDefinition"]=true;
        result.creationContext["readOnlyReason"]="流式对象仅展示脱敏定义，修改连接及配置请使用原生 ALTER SQL。";
    }
    return result;
}

QString materializeObjectSql(const CatalogNode& node,bool drop,const QString& newName,bool cascade) {
    if (isSystemCatalogNode(driver,node)) fail("Materialize 系统对象仅供查看。");
    return (drop ? "DROP " : "ALTER ")+keyword(node.kind)+" "+materializeQualifiedName(node)+
        (drop ? (cascade ? " CASCADE" : " RESTRICT") : " RENAME TO "+ident(newName));
}

QString materializeReplacementSql(const CatalogNode& node,const QString& definition,const QString& stagingName) {
    if (node.kind!="materializedView") fail("请选择 Materialize 物化视图。");
    auto staged=node;
    staged.object=stagingName;
    return "CREATE REPLACEMENT MATERIALIZED VIEW "+materializeQualifiedName(staged)+" FOR "+
        materializeQualifiedName(node)+createSuffix(node,definition);
}

SourceDesignResult applyMaterializeSource(const ConnectionProfile& profile,const SourceDefinition& before,
                                           const CatalogNode& node,const QString& sql,bool remove,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    std::unique_ptr<Database> db;
    CatalogNode staged;
    bool attempted=false;
    bool applying=false;
    try {
        if (profile.readOnly || profile.http.enabled || !materializeSourceKind(node.kind) || isSystemCatalogNode(driver,node))
            fail("请选择可写 Materialize 用户对象。");
        if (before.exists && (before.node.database!=node.database || before.node.kind!=node.kind ||
            before.node.schema!=node.schema || before.node.object!=node.object))
            fail("Materialize 编辑对象身份已变化。");
        auto target=scopeDatabase(profile,node);
        target.advanced.initialSql.clear();
        db=connectDatabase(target);
        if (before.exists) {
            const auto live=readMaterializeSource(*db,before.node,cancel);
            if (live.node.key!=before.node.key || live.sql!=before.sql) fail("Materialize 对象已变化，请重新读取。");
        }
        if (remove) {
            if (!before.exists) fail("请选择已保存的 Materialize 对象。");
            attempted=true;
            read(*db,materializeObjectSql(before.node,true),cancel,1);
            result.applied=result.deleted=true;
            return result;
        }
        const auto body=createSuffix(node,sql);
        if (!before.exists) {
            attempted=true;
            read(*db,"CREATE "+keyword(node.kind)+" "+materializeQualifiedName(node)+body,cancel,1);
        } else if (node.kind=="view") {
            // Materialize replaces the catalog item. Preserve the owner's access
            // and stop when replacement would discard another role's grant.
            const auto permissions=read(*db,"SELECT r.name=current_user,COALESCE(array_length(v.privileges,1),0),"
                "c.comment FROM mz_catalog.mz_views v JOIN mz_catalog.mz_roles r ON r.id=v.owner_id"
                " LEFT JOIN mz_internal.mz_comments c ON c.id=v.id AND c.object_sub_id IS NULL"
                " WHERE v.id="+idPredicate(before.node.key),cancel,2);
            if (permissions.rows.size()!=1 || !flag(permissions.rows.front().value(0)) ||
                permissions.rows.front().value(1).toInt()>1)
                fail("替换普通视图需要用所有者账号执行。请先处理已授予其他角色的权限。");
            attempted=true;
            read(*db,"CREATE OR REPLACE VIEW "+materializeQualifiedName(node)+body,cancel,1);
            result.applied=true;
            const auto comment=permissions.rows.front().value(2).toString();
            if (!comment.isEmpty())
                read(*db,"COMMENT ON VIEW "+materializeQualifiedName(node)+" IS "+lit(comment),cancel,1);
        } else if (node.kind=="materializedView") {
            auto replacement=node;
            replacement.object="navidog_replacement_"+QUuid::createUuid().toString(QUuid::Id128).left(16);
            replacement.key.clear();
            attempted=true;
            staged=replacement;
            read(*db,materializeReplacementSql(node,sql,replacement.object),cancel,1);
            const auto identity=read(*db,materializeDefinitionSql(staged),cancel,2,1048576);
            if (identity.rows.size()!=1 || !identity.rows.front().value(0).toString().startsWith('u'))
                fail("无法核对替换视图的目录身份。");
            staged.key=identity.rows.front().value(0).toString();
            QElapsedTimer timer;
            timer.start();
            bool ready=false;
            while (!ready && timer.elapsed()<20000) {
                const auto rows=read(*db,"SELECT count(*),COALESCE(bool_and(hydrated),false)"
                    " FROM mz_internal.mz_hydration_statuses WHERE object_id="+idPredicate(staged.key),cancel,1);
                ready=rows.rows.size()==1 && rows.rows.front().value(0).toInt()>0 && flag(rows.rows.front().value(1));
                if (!ready) QThread::msleep(250);
            }
            if (!ready) fail("替换视图尚未完成数据准备，原视图仍在使用中。");
            if (readMaterializeSource(*db,before.node,cancel).sql!=before.sql)
                fail("原 Materialize 物化视图在等待期间已变化。");
            applying=true;
            read(*db,"ALTER MATERIALIZED VIEW "+materializeQualifiedName(node)+" APPLY REPLACEMENT "+
                materializeQualifiedName(staged),cancel,1);
        } else fail("现有 Materialize 流式对象请通过原生 ALTER SQL 修改。");
        result.applied=true;
        try {
            auto current=node;
            current.key.clear();
            result.definition=readMaterializeSource(*db,current,cancel);
        } catch (const std::exception& e) { result.refreshError=QString::fromUtf8(e.what()); }
    } catch (const std::exception& e) {
        result.cancelled=cancel->load();
        result.error=QString::fromUtf8(e.what());
        result.partial=attempted;
        if (!staged.key.isEmpty() && !applying && db) {
            try {
                const auto cleanup=cancellation();
                const auto live=read(*db,materializeDefinitionSql(staged),cleanup,2,1048576);
                if (live.rows.size()!=1) fail("替换视图已变化。");
                read(*db,materializeObjectSql(staged,true),cleanup,1);
                result.partial=false;
            } catch (const std::exception&) {
                result.warning="请在目录中核对替换对象 "+staged.object+"。";
            }
        } else if (!staged.object.isEmpty()) result.warning="请在目录中核对替换对象 "+staged.object+"。";
    }
    return result;
}

QString exportMaterializeStructure(const ConnectionProfile& profile,const CatalogNode& scope,const QString& path,
                                    const TaskContext& task) {
    try {
        if ((scope.kind!="database" && scope.kind!="schema") || isSystemCatalogNode(driver,scope) || path.isEmpty())
            fail("请选择 Materialize 用户数据库或 Schema 与目标 SQL 文件。");
        auto target=scopeDatabase(profile,scope);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        const bool wholeDatabase=scope.kind=="database";
        const auto predicate=" WHERE "+databaseWhere(scope.database)+
            (wholeDatabase ? QString{} : " AND s.name="+lit(scope.schema));
        const auto namespaces=read(*db,"SELECT s.id,s.name,d.id,d.name"+fromSchemas()+predicate+
            " ORDER BY s.name",task.cancel,4000);
        if (!wholeDatabase && (namespaces.rows.size()!=1 ||
            (!scope.key.isEmpty() && namespaces.rows.front().value(0).toString()!=scope.key)))
            fail("Materialize Schema 身份已变化，请刷新。");
        if (wholeDatabase) {
            const auto identity=read(*db,"SELECT id FROM mz_catalog.mz_databases WHERE name="+lit(scope.database),task.cancel,2);
            if (identity.rows.size()!=1 || (!scope.key.isEmpty() && identity.rows.front().value(0).toString()!=scope.key))
                fail("Materialize 数据库身份已变化，请刷新。");
        }
        const auto rows=read(*db,"SELECT o.id,o.type,s.name,o.name,o2.create_sql,v.create_sql,m.create_sql,"
            "i.create_sql,t.create_sql,src.redacted_create_sql,sink.redacted_create_sql,c.comment"+fromObjects()+
            " LEFT JOIN mz_catalog.mz_tables o2 ON o2.id=o.id LEFT JOIN mz_catalog.mz_views v ON v.id=o.id"
            " LEFT JOIN mz_catalog.mz_materialized_views m ON m.id=o.id LEFT JOIN mz_catalog.mz_indexes i ON i.id=o.id"
            " LEFT JOIN mz_catalog.mz_types t ON t.id=o.id LEFT JOIN mz_catalog.mz_sources src ON src.id=o.id"
            " LEFT JOIN mz_catalog.mz_sinks sink ON sink.id=o.id LEFT JOIN mz_internal.mz_comments c"
            " ON c.id=o.id AND c.object_sub_id IS NULL"+predicate+
            " AND o.type IN ('table','view','materialized-view','index','type','source','sink')"
            " ORDER BY o.id",task.cancel,4000,1048576);
        struct Object { QString sql, comment; CatalogNode node; };
        QMap<QString,Object> objects;
        QSet<QString> omitted;
        for (const auto& row : rows.rows) {
            CatalogNode node;
            node.database=scope.database;
            node.key=row.value(0).toString();
            node.kind=appKind(row.value(1).toString());
            node.schema=row.value(2).toString();
            node.object=row.value(3).toString();
            const QStringList kinds{"table","view","materializedView","index","type","streamSource","streamSink"};
            const auto sql=row.value(4+kinds.indexOf(node.kind)).toString();
            const auto recipe=sql.trimmed();
            if (recipe.isEmpty() || !node.key.startsWith('u') ||
                node.kind=="streamSource" || node.kind=="streamSink" ||
                recipe.startsWith("CREATE REPLACEMENT MATERIALIZED VIEW",Qt::CaseInsensitive) ||
                (node.kind=="table" && !userTable(node,recipe))) {
                omitted.insert(node.key);
                continue;
            }
            objects.insert(node.key,{recipe,row.value(11).toString(),std::move(node)});
        }
        const auto deps=read(*db,"SELECT dep.object_id,dep.referenced_object_id"
            " FROM mz_internal.mz_object_dependencies dep JOIN mz_catalog.mz_objects o ON o.id=dep.object_id"
            " JOIN mz_catalog.mz_schemas s ON s.id=o.schema_id"
            " JOIN mz_catalog.mz_databases d ON d.id=s.database_id"+predicate,task.cancel,50000);
        QHash<QString,QSet<QString>> dependencies;
        for (const auto& row : deps.rows) {
            const auto id=row.value(0).toString(), parent=row.value(1).toString();
            if (id!=parent && objects.contains(id) && (objects.contains(parent) || omitted.contains(parent)))
                dependencies[id].insert(parent);
        }
        bool changed=true;
        while (changed) {
            changed=false;
            for (auto it=objects.cbegin(); it!=objects.cend(); ++it) {
                if (omitted.contains(it.key())) continue;
                for (const auto& dep : dependencies.value(it.key())) {
                    if (!omitted.contains(dep)) continue;
                    omitted.insert(it.key());
                    changed=true;
                    break;
                }
            }
        }
        auto emitSql=[](QSaveFile& output,const QString& text) {
            const auto bytes=text.toUtf8();
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        };
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        emitSql(output,"-- Materialize SQL structure. Provision referenced clusters and external objects before restoring.\n"
            "-- Sources, sinks, source-backed tables, secrets and their known dependents are omitted.\n");
        if (!omitted.isEmpty()) emitSql(output,"-- Omitted objects in selected scope: "+QString::number(omitted.size())+".\n");
        if (wholeDatabase) emitSql(output,"CREATE DATABASE "+ident(scope.database)+";\n");
        for (const auto& row : namespaces.rows)
            emitSql(output,"CREATE SCHEMA IF NOT EXISTS "+ident(row.value(3).toString())+"."+ident(row.value(1).toString())+";\n");
        QSet<QString> remaining;
        for (auto it=objects.cbegin(); it!=objects.cend(); ++it)
            if (!omitted.contains(it.key())) remaining.insert(it.key());
        const auto total=remaining.size();
        qint64 done=0;
        while (!remaining.isEmpty()) {
            if (task.cancel->load()) fail("导出已停止。");
            bool ready=false;
            for (auto it=objects.cbegin(); it!=objects.cend(); ++it) {
                if (!remaining.contains(it.key()) || dependencies.value(it.key()).intersects(remaining)) continue;
                auto sql=it->sql;
                if (!sql.endsWith(';')) sql+=';';
                emitSql(output,sql+"\n");
                if (!it->comment.isEmpty()) emitSql(output,"COMMENT ON "+keyword(it->node.kind)+" "+
                    materializeQualifiedName(it->node)+" IS "+lit(it->comment)+";\n");
                remaining.remove(it.key());
                if (task.report) task.report({++done,total,TaskUnit::Items,"正在导出 Materialize 结构"});
                ready=true;
            }
            if (!ready) fail("Materialize 导出范围内存在无法排序的依赖。");
        }
        if (task.cancel->load()) fail("导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& e) { return QString::fromUtf8(e.what()); }
}

} // namespace navidog
