#include "navidog/analytical_jdbc.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/olap_workbench.hpp"

#include "jdbc_catalog.hpp"
#include "table_design_internal.hpp"
#include <QSaveFile>
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>

namespace navidog {
namespace {
using K=DatabaseKind;
using design::fail;

QString fieldDefinition(const TableColumn& column,K kind) {
    design::name(column.name);
    const auto type=column.type.simplified();
    const auto tokens=design::tokens(type,kind);
    if (tokens.isEmpty() || tokens.front().kind!=sql::TokenKind::Word)
        fail("请填写字段类型。");
    static const QSet<QString> modifiers{"DEFAULT","NULL","NOT","KEY","COMMENT","COLLATE","AS","IDENTITY","AUTO_INCREMENT","ENCODING"};
    int depth=0;
    for (const auto& token:tokens) {
        if (token.kind==sql::TokenKind::Comment || (!depth && modifiers.contains(token.text.toUpper())))
            fail("字段类型栏仅填写类型。");
        if (token.kind!=sql::TokenKind::Symbol) continue;
        if (token.text=="(" || token.text=="<") ++depth;
        else if (token.text==")" || token.text==">") --depth;
        else if (!depth || (token.text!="," && token.text!=":")) fail("字段类型格式无效。");
        if (depth<0) fail("字段类型括号不匹配。");
    }
    if (depth || column.autoIncrement || !column.generatedExpression.isEmpty() || !column.collation.isEmpty())
        fail("请使用原生 SQL 配置标识列、生成列或特殊类型。");
    auto definition=quoteIdentifier(column.name,kind)+" "+type;
    if (kind==K::GBase8a && !column.nullable) definition+=" NOT NULL";
    if (!column.defaultExpression.isEmpty()) {
        design::expression(column.defaultExpression,kind);
        definition+=" DEFAULT "+column.defaultExpression;
    }
    if (kind!=K::GBase8a && !column.nullable) definition+=" NOT NULL";
    return definition;
}
}

bool hasAnalyticalJdbcWorkbench(K kind) {
    return kind==K::Vertica || kind==K::Teradata || kind==K::Exasol || kind==K::GBase8a || kind==K::Phoenix;
}

bool analyticalJdbcDatabaseScope(K kind) {
    return kind==K::Teradata || kind==K::GBase8a;
}

QString analyticalJdbcName(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto scope=analyticalJdbcDatabaseScope(profile.driver) ? node.database : node.schema;
    design::name(node.object);
    if (profile.driver==K::Phoenix && scope.isEmpty()) return quoteIdentifier(node.object,profile.driver);
    design::name(scope);
    return quoteIdentifier(scope,profile.driver)+"."+quoteIdentifier(node.object,profile.driver);
}

QString exportVerticaSchema(const ConnectionProfile& p,const CatalogNode& node,const QString& destination,const TaskContext& task) {
    try {
        if (p.driver!=K::Vertica || node.kind!="schema" || isSystemCatalogNode(p.driver,node))
            fail("请选择 Vertica 用户 Schema。");
        auto connection=p;
        connection.advanced.initialSql.clear();
        const auto db=connectDatabase(connection);
        const auto sql="SELECT EXPORT_OBJECTS('', "+design::lit(quoteIdentifier(node.schema,p.driver),p.driver)+")";
        const auto result=design::read(*db,sql,task.cancel);
        if (result.rows.isEmpty()) fail("未读取到完整 Schema 定义。");
        QSaveFile file(destination);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        for (const auto& row:result.rows) {
            if (task.cancel->load()) fail("导出已停止。");
            const auto bytes=row.value(0).toString().toUtf8()+"\n";
            if (file.write(bytes)!=bytes.size()) fail(file.errorString());
        }
        if (task.cancel->load()) fail("导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString verticaWritableTableId(Database& db,const CatalogNode& node,const Cancellation& cancel,bool requirePrimaryKey) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(K::Vertica,node))
        return {};
    const auto match=db.executeBound(
        "SELECT t.table_id FROM v_catalog.tables t WHERE t.table_schema=? AND t.table_name=? "
        "AND NOT t.is_system_table AND NOT t.is_temp_table AND NOT t.is_flextable "
        "AND t.immutable_rows_since_timestamp IS NULL AND COALESCE(t.table_definition,'')=''" +
        QString(requirePrimaryKey ?
            " AND EXISTS (SELECT 1 FROM v_catalog.primary_keys pk WHERE pk.table_schema=t.table_schema "
            "AND pk.table_name=t.table_name AND pk.is_enabled)" : ""),
        {node.schema,node.object},{2,8192,1024},cancel);
    if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
        return {};
    const auto current=db.execute("SELECT CURRENT_DATABASE()",{2,8192,1024},cancel);
    if (current.cancelled || current.truncated || current.cellTruncated || !current.error.isEmpty() || current.rows.size()!=1)
        return {};
    const auto database=current.rows.front().value(0).toString();
    const auto tableId=match.rows.front().value(0).toString();
    if (database.isEmpty() || tableId.isEmpty() ||
        (!node.database.isEmpty() && node.database.compare(database,Qt::CaseInsensitive)!=0))
        return {};
    return database+"/"+tableId;
}

bool verticaScalarColumn(const TableColumn& column) {
    const auto type=column.type.section('(',0,0).simplified().toUpper();
    static const QSet<QString> scalar{"BOOL","BOOLEAN","INT","INTEGER","BIGINT","SMALLINT","TINYINT","INT8",
        "NUMERIC","DECIMAL","NUMBER","FLOAT","FLOAT8","DOUBLE","DOUBLE PRECISION","REAL",
        "CHAR","CHARACTER","VARCHAR","CHARACTER VARYING","LONG VARCHAR","BINARY","VARBINARY","LONG VARBINARY",
        "DATE","TIME","TIMESTAMP","TIMESTAMPTZ","TIMESTAMPLTZ","TIMESTAMP WITH TIME ZONE","UUID"};
    return scalar.contains(type);
}

QString teradataWritableTableId(Database& db,const CatalogNode& node,const Cancellation& cancel,bool requirePrimaryKey) {
    if (node.kind!="table" || node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(K::Teradata,node))
        return {};
    const auto match=db.executeBound(
        "SELECT DatabaseName,TableName,CreateTimeStamp,LastAlterTimeStamp,PrimaryKeyIndexId "
        "FROM DBC.TablesVX WHERE DatabaseName=? AND TableName=? AND TableKind IN ('T','O') "
        "AND CommitOpt='N' AND QueueFlag='N' AND COALESCE(TemporalProperty,'N')='N'",
        {node.database,node.object},{2,8192,1024},cancel);
    if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
        return {};
    const auto& identity=match.rows.front();
    if (identity.size()!=5 || identity[2].isNull() || (requirePrimaryKey && identity[4].isNull()))
        return {};
    QByteArray bytes;
    QDataStream stream(&bytes,QIODevice::WriteOnly);
    stream<<identity;
    return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
}

bool teradataScalarColumn(const TableColumn& column) {
    const auto type=column.type.section('(',0,0).simplified().toUpper();
    static const QSet<QString> scalar{"BYTEINT","SMALLINT","INTEGER","INT","BIGINT","DECIMAL","NUMERIC","NUMBER",
        "FLOAT","REAL","DOUBLE PRECISION","CHAR","CHARACTER","VARCHAR","CHARACTER VARYING",
        "BYTE","VARBYTE","DATE","TIME","TIMESTAMP"};
    return scalar.contains(type);
}

QString teradataWriteLockSql(const QString& table) {
    return "LOCKING TABLE "+table+" FOR WRITE NOWAIT SELECT TOP 1 1 FROM "+table;
}

QString exasolWritableTableId(Database& db,const CatalogNode& node,const Cancellation& cancel,bool requirePrimaryKey) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(K::Exasol,node))
        return {};
    const auto match=db.executeBound(
        "SELECT t.table_object_id FROM EXA_ALL_TABLES t WHERE t.table_schema=? AND t.table_name=? "
        "AND NOT t.table_is_virtual"+
        QString(requirePrimaryKey ?
            " AND EXISTS (SELECT 1 FROM EXA_ALL_CONSTRAINTS pk WHERE pk.constraint_schema=t.table_schema "
            "AND pk.constraint_table=t.table_name AND pk.constraint_type='PRIMARY KEY' AND pk.constraint_enabled)" : ""),
        {node.schema,node.object},{2,8192,1024},cancel);
    if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
        return {};
    return match.rows.front().value(0).toString();
}

bool exasolScalarColumn(const TableColumn& column) {
    const auto type=column.type.section('(',0,0).simplified().toUpper();
    static const QSet<QString> scalar{"BOOL","BOOLEAN","DECIMAL","NUMERIC","NUMBER","SMALLINT","INTEGER","INT","BIGINT",
        "DOUBLE","DOUBLE PRECISION","FLOAT","REAL","CHAR","CHARACTER","VARCHAR","CHARACTER VARYING","DATE","TIMESTAMP"};
    return scalar.contains(type);
}

QString analyticalJdbcSchemaSql(K kind,const QString& schema) {
    design::name(schema);
    if (kind==K::Exasol)
        return "SELECT schema_name,schema_owner,schema_comment FROM EXA_ALL_SCHEMAS WHERE schema_name="+design::lit(schema,kind);
    if (kind==K::Vertica)
        return "SELECT schema_name,schema_owner FROM v_catalog.schemata WHERE schema_name="+design::lit(schema,kind);
    return {};
}

namespace {
QString phoenixSchemaPredicate(const QString& schema) {
    return schema.isEmpty()?QString("TABLE_SCHEM IS NULL"):"TABLE_SCHEM="+phoenixLiteral(schema);
}

QString phoenixCatalogPredicate(const CatalogNode& node) {
    return phoenixSchemaPredicate(node.schema)+" AND TABLE_NAME="+phoenixLiteral(node.object)+
        " AND COLUMN_NAME IS NULL AND COLUMN_FAMILY IS NULL";
}

QString phoenixColumn(const TableColumn& column) {
    if (!column.comment.isEmpty() || !column.generatedExpression.isEmpty() || column.autoIncrement)
        fail("Phoenix 字段设计支持基本类型、默认值和主键。");
    auto definition=fieldDefinition(column,K::Phoenix);
    if (!column.attributes.isEmpty())
        definition=quoteIdentifier(column.attributes,K::Phoenix)+"."+definition;
    return definition;
}

QString phoenixCreateIndex(const TableObject& index,const TableDefinition& table,const QString& relation) {
    if (index.kind!=TableObjectKind::Index || index.unique || index.constraint ||
        !index.comment.isEmpty() || !index.predicate.isEmpty()) fail("Phoenix 二级索引不支持唯一约束、注释及谓词。");
    design::name(index.name);
    const auto columns=parseIdentifierList(index.expression,K::Phoenix);
    QSet<QString> available;
    for (const auto& column:table.columns) available.insert(column.name);
    if (columns.isEmpty()) fail("请选择索引字段。");
    for (const auto& column:columns) if (!available.remove(column)) fail("索引字段必须存在且不能重复。");
    const auto mode=index.method.toUpper();
    if (!QStringList{"","GLOBAL","LOCAL"}.contains(mode)) fail("请选择 GLOBAL 或 LOCAL 索引。");
    return QString(mode=="LOCAL"?"CREATE LOCAL INDEX ":"CREATE INDEX ")+quoteIdentifier(index.name,K::Phoenix)+
        " ON "+relation+" ("+formatIdentifierList(columns,K::Phoenix)+")";
}

QStringList phoenixTableChanges(const ConnectionProfile& profile,const TableDefinition& before,const TableDefinition& after) {
    const auto relation=analyticalJdbcName(profile,after.node);
    if (!after.comment.isEmpty()) fail("Phoenix 表设计没有 COMMENT ON TABLE 入口。");
    QStringList statements;
    QSet<QString> names,origins;
    QMap<int,QString> primary;
    for (const auto& column:after.columns) {
        design::name(column.name);
        if (names.contains(column.name)) fail("字段名称不能重复。");
        names.insert(column.name);
        if (!column.originalName.isEmpty()) {
            if (origins.contains(column.originalName)) fail("字段已被重复引用。");
            origins.insert(column.originalName);
        }
        if (column.primaryKey) {
            if (primary.contains(column.primaryKey) || !column.attributes.isEmpty())
                fail("主键字段不能重复或属于列族。");
            primary.insert(column.primaryKey,quoteIdentifier(column.name,K::Phoenix));
        }
    }
    if (!before.exists) {
        if (primary.isEmpty()) fail("Phoenix 表必须包含主键。");
        QStringList fields;
        for (const auto& column:after.columns) fields<<phoenixColumn(column);
        const auto key=after.primaryKeyName.isEmpty()?QString("PK"):after.primaryKeyName;
        fields<<"CONSTRAINT "+quoteIdentifier(key,K::Phoenix)+" PRIMARY KEY ("+primary.values().join(", ")+")";
        statements<<"CREATE TABLE "+relation+" (\n    "+fields.join(",\n    ")+"\n)";
    } else {
        if (relation!=analyticalJdbcName(profile,before.node) || before.primaryKeyName!=after.primaryKeyName)
            fail("Phoenix 不支持通过表设计重命名表或修改主键约束。");
        for (const auto& index:before.objects) {
            const auto match=std::find_if(after.objects.cbegin(),after.objects.cend(),
                [&](const auto& item){return item.originalName==index.originalName;});
            if (match==after.objects.cend())
                statements<<"DROP INDEX "+quoteIdentifier(index.name,K::Phoenix)+" ON "+relation;
            else if (*match!=index) {
                auto comparable=*match;
                comparable.enabled=index.enabled;
                if (comparable!=index || !QStringList{"a","e","d"}.contains(index.comment))
                    fail("已有索引只支持切换可用性。需要重建的索引请使用原生 SQL。");
                statements<<"ALTER INDEX "+quoteIdentifier(index.name,K::Phoenix)+" ON "+relation+
                    (match->enabled?" USABLE":" UNUSABLE");
            }
        }
        for (const auto& column:before.columns) {
            const auto match=std::find_if(after.columns.cbegin(),after.columns.cend(),
                [&](const auto& item){return item.originalName==column.name;});
            if (match==after.columns.cend()) {
                if (column.primaryKey || !column.protectedReason.isEmpty())
                    fail("Phoenix 主键或受保护的字段不能删除。");
                const auto prefix=column.attributes.isEmpty()?QString{}:quoteIdentifier(column.attributes,K::Phoenix)+".";
                statements<<"ALTER TABLE "+relation+" DROP COLUMN "+prefix+quoteIdentifier(column.name,K::Phoenix);
            } else if (*match!=column) fail("Phoenix 已有字段支持删除，修改类型、名称和属性需要原生迁移。");
        }
        for (const auto& column:after.columns) {
            if (!column.originalName.isEmpty()) {
                if (std::none_of(before.columns.cbegin(),before.columns.cend(),
                    [&](const auto& original){return original.name==column.originalName;})) fail("原字段已变化，请刷新表结构。");
                continue;
            }
            if (!column.nullable)
                fail("Phoenix 已有表只能新增可空字段。");
            if (!column.primaryKey)
                statements<<"ALTER TABLE "+relation+" ADD "+phoenixColumn(column);
        }
    }
    if (before.exists) {
        const auto keyCount=primaryKeyColumns(before).size();
        QStringList appended;
        int position=keyCount;
        for (const auto field:primaryKeyColumns(after)) {
            const auto& column=after.columns[field];
            if (!column.originalName.isEmpty()) continue;
            if (column.primaryKey!=++position)
                fail("请将新字段追加到现有 Phoenix 主键的末尾。");
            appended<<phoenixColumn(column)+" NULL PRIMARY KEY";
        }
        if (!appended.isEmpty())
            statements<<"ALTER TABLE "+relation+" ADD "+appended.join(", ");
    }
    for (const auto& index:after.objects) {
        if (std::none_of(before.objects.cbegin(),before.objects.cend(),
            [&](const auto& item){return item.originalName==index.originalName && !index.originalName.isEmpty();})) {
            if (!index.originalName.isEmpty()) fail("原索引已变化，请刷新表结构。");
            statements<<phoenixCreateIndex(index,after,relation);
        }
    }
    return statements;
}

TableDefinition readPhoenixTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                 const Cancellation& cancel,bool details) {
    auto table=readJdbcTable(db,node,cancel,node.kind=="table",true);
    table.engine=node.kind=="table"?"HBASE":"VIEW";
    table.detailsLoaded=details;
    QSet<QString> columnNames;
    for (const auto& column:table.columns) {
        if (column.name.isEmpty() || columnNames.contains(column.name))
            fail("此表包含同名列族字段，请使用限定列族的原生 SQL。");
        columnNames.insert(column.name);
    }
    if (node.kind=="view") return table;
    const auto header=design::read(db,"SELECT TABLE_TYPE,TABLE_SEQ_NUM FROM SYSTEM.CATALOG WHERE "+
        phoenixCatalogPredicate(node)+" AND TENANT_ID IS NULL",cancel);
    if (header.rows.size()!=1 || header.rows.front().value(0).toString()!="u")
        fail("未读取到唯一 Phoenix 基表；租户专用对象请使用原生会话。");
    table.node.tableProperties["phoenixSequence"]=header.rows.front().value(1);
    try {
        table.node.key=phoenixWritableTableId(db,node,cancel);
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        table.node.key.clear();
    }
    table.node.tableProperties["phoenixWritable"]=!table.node.key.isEmpty();
    const auto families=design::read(db,"SELECT COLUMN_NAME,COLUMN_FAMILY FROM SYSTEM.CATALOG WHERE "+
        phoenixSchemaPredicate(node.schema)+" AND TABLE_NAME="+phoenixLiteral(node.object)+
        " AND TENANT_ID IS NULL AND COLUMN_NAME IS NOT NULL AND COLUMN_FAMILY IS NOT NULL",cancel);
    QHash<QString,QString> columns;
    for (const auto& row:families.rows) columns.insert(row.value(0).toString(),row.value(1).toString());
    for (auto& column:table.columns) column.attributes=columns.value(column.name);
    if (!details) return table;
    const auto indexes=design::read(db,"SELECT TABLE_NAME,INDEX_TYPE,INDEX_STATE FROM SYSTEM.CATALOG WHERE "+
        phoenixSchemaPredicate(node.schema)+" AND DATA_TABLE_NAME="+phoenixLiteral(node.object)+
        " AND TENANT_ID IS NULL AND TABLE_TYPE='i' AND COLUMN_NAME IS NULL AND COLUMN_FAMILY IS NULL ORDER BY TABLE_NAME",cancel);
    for (const auto& row:indexes.rows) {
        const auto indexName=row.value(0).toString();
        if (indexName.isEmpty()) fail("Phoenix 索引目录缺少名称。");
        TableObject index;
        index.name=index.originalName=indexName;
        index.method=row.value(1).toInt()==2?"LOCAL":"GLOBAL";
        index.comment=row.value(2).toString();
        index.enabled=index.comment=="a" || index.comment=="e";
        table.objects<<index;
    }
    auto structure=table;
    structure.objects.clear();
    for (auto& column:structure.columns) column.originalName.clear();
    try {
        table.rawSql=phoenixNativeDdl(db,profile,node,cancel);
    } catch (const std::exception&) {
        if (cancel->load()) throw;
    }
    if (table.rawSql.isEmpty() && !primaryKeyColumns(structure).isEmpty()) {
        try {
            table.rawSql="-- 由 Phoenix 字段目录生成的逻辑表定义\n"+phoenixTableChanges(profile,{},structure).front()+";";
        } catch (const std::exception&) {
            // The live structure remains available for data reads even when an advanced type cannot be replayed.
        }
    }
    return table;
}
}

QString analyticalJdbcDefinitionSql(const ConnectionProfile& p,const CatalogNode& node) {
    const auto kind=p.driver;
    if (kind==K::Phoenix) {
        if (node.kind=="schema")
            return "SELECT DISTINCT TABLE_SCHEM FROM SYSTEM.CATALOG WHERE "+phoenixSchemaPredicate(node.schema);
        if (node.kind=="view")
            return "SELECT VIEW_STATEMENT,TABLE_SEQ_NUM FROM SYSTEM.CATALOG WHERE "+phoenixCatalogPredicate(node)+" AND TABLE_TYPE='v' AND TENANT_ID IS NULL";
        return {};
    }
    if (node.kind=="schema") return analyticalJdbcSchemaSql(kind,node.schema);
    if (kind==K::GBase8a && node.kind=="database")
        return "SELECT schema_name,default_character_set_name,default_collation_name FROM information_schema.schemata WHERE schema_name="+olapString(node.database);
    if (kind==K::Teradata && node.kind=="database")
        return "SELECT DatabaseName,OwnerName,PermSpace,SpoolSpace,TempSpace FROM DBC.DatabasesV WHERE DatabaseName="+design::lit(node.database,kind);
    if (kind==K::GBase8a && node.kind=="materializedView") return "SHOW CREATE VIEW "+analyticalJdbcName(p,node);
    if (node.kind!="table" && node.kind!="view") return {};
    const auto name=analyticalJdbcName(p,node);
    if (kind==K::Exasol && node.kind=="view")
        return "SELECT view_text,scope_schema FROM EXA_ALL_VIEWS WHERE view_schema="+design::lit(node.schema,kind)+
            " AND view_name="+design::lit(node.object,kind);
    if (kind==K::GBase8a) return QString(node.kind=="view"?"SHOW CREATE VIEW ":"SHOW CREATE TABLE ")+name;
    if (kind==K::Teradata) return QString(node.kind=="view"?"SHOW VIEW ":"SHOW TABLE ")+name;
    if (kind==K::Vertica) {
        if (node.kind=="view")
            return "SELECT view_definition,inherit_privileges FROM v_catalog.views WHERE table_schema="+
                design::lit(node.schema,kind)+" AND table_name="+design::lit(node.object,kind)+" AND NOT is_local_temp_view";
        return "SELECT EXPORT_TABLES('', "+design::lit(name,kind)+")";
    }
    return {};
}

namespace {
QString gbaseFullTableDdl(Database& db,const ConnectionProfile& profile,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=db.executeDefinition("SHOW FULL CREATE TABLE "+analyticalJdbcName(profile,node),
        {2,4*1024*1024,4*1024*1024},cancel);
    if (result.cancelled || result.truncated || result.cellTruncated || !result.error.isEmpty() || result.rows.size()!=1)
        return {};
    return result.rows.front().value(1).toString();
}

QString gbaseDdlIdentity(Database& db,const QString& ddl,const Cancellation& cancel) {
    const auto ts=design::tokens(ddl,K::GBase8a);
    QString tableId,ownerId;
    bool express=false;
    for (qsizetype i=0;i+3<ts.size();++i) {
        if (ts[i].kind!=sql::TokenKind::Word) continue;
        if (ts[i].text.compare("ENGINE",Qt::CaseInsensitive)==0 && ts[i+1].text=="=" &&
            ts[i+2].text.compare("EXPRESS",Qt::CaseInsensitive)==0) express=true;
        if (ts[i+1].text!="(" || ts[i+3].text!=")") continue;
        bool valid=false;
        ts[i+2].text.toULongLong(&valid);
        if (!valid) continue;
        if (ts[i].text.compare("TID",Qt::CaseInsensitive)==0) tableId=ts[i+2].text;
        if (ts[i].text.compare("UID",Qt::CaseInsensitive)==0) ownerId=ts[i+2].text;
    }
    if (!express || tableId.isEmpty() || ownerId.isEmpty()) return {};
    const auto active=db.execute("SELECT VC()",{2,8192,1024},cancel);
    if (active.cancelled || active.truncated || active.cellTruncated || !active.error.isEmpty() ||
        active.rows.size()!=1 || active.rows.front().isEmpty()) return {};
    return active.rows.front().value(0).toString()+"/"+ownerId+"/"+tableId;
}

QStringList gbaseEnforcedPrimaryKey(const QString& ddl) {
    const auto ts=design::tokens(ddl,K::GBase8a);
    const auto is=[&](qsizetype index,const QString& word) {
        return ts.value(index).kind==sql::TokenKind::Word &&
            ts.value(index).text.compare(word,Qt::CaseInsensitive)==0;
    };
    for (qsizetype i=0;i+6<ts.size();++i) {
        if (!is(i,"PRIMARY") || !is(i+1,"KEY") || ts[i+2].text!="(") continue;
        auto end=i+3;
        while (end<ts.size() && ts[end].text!=")") ++end;
        if (end>=ts.size() || !is(end+1,"USING") || !is(end+2,"HASH") || !is(end+3,"GLOBAL"))
            continue;
        QStringList key;
        for (auto field=i+3;field<end;field+=2) {
            const auto& token=ts[field];
            const bool quoted=token.kind==sql::TokenKind::String && token.text.startsWith('"') && token.text.endsWith('"');
            if ((!quoted && token.kind!=sql::TokenKind::Identifier && token.kind!=sql::TokenKind::Word) ||
                (field+1<end && ts[field+1].text!=",") || field+2==end)
                return {};
            const auto name=design::unquote(token.text);
            if (name.isEmpty() || key.contains(name)) return {};
            key<<name;
        }
        return key;
    }
    return {};
}

QString gbaseColumn(const TableColumn& column) {
    auto definition=fieldDefinition(column,K::GBase8a);
    if (!column.comment.isEmpty()) definition+=" COMMENT "+olapString(column.comment);
    return definition;
}

QString gbaseIndex(const TableObject& item,const TableDefinition& table,const QString& relation) {
    if (item.kind!=TableObjectKind::Index || item.unique || item.constraint || !item.protectedReason.isEmpty())
        fail("此入口支持本地或全局 HASH 索引。");
    design::name(item.name);
    const auto keys=parseIdentifierList(item.expression,K::GBase8a);
    if (keys.size()!=1 || std::none_of(table.columns.cbegin(),table.columns.cend(),
            [&](const auto& field){return field.name==keys.front();})) fail("请选择单个 HASH 索引字段。");
    const auto method=item.method.trimmed().toUpper();
    if (!QStringList{"","HASH","LOCAL HASH","GLOBAL HASH"}.contains(method))
        fail("请选择 HASH 或 GLOBAL HASH。");
    return "CREATE INDEX "+quoteIdentifier(item.name,K::GBase8a)+" ON "+relation+
        " ("+formatIdentifierList(keys,K::GBase8a)+") USING HASH"+(method=="GLOBAL HASH"?" GLOBAL":"");
}

TableDefinition readGBaseTable(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=node;
    const auto name=analyticalJdbcName(p,node);
    const auto ddl=design::read(db,analyticalJdbcDefinitionSql(p,node),cancel);
    table.rawSql=ddl.rows.value(0).value(1).toString();
    if (ddl.rows.size()!=1 || table.rawSql.isEmpty()) fail("未读取到 GBase 8a 对象定义。");
    const auto engine=QRegularExpression(R"(\bENGINE\s*=\s*(\w+))",QRegularExpression::CaseInsensitiveOption).match(table.rawSql);
    table.engine=engine.captured(1).toUpper();
    table.tablespace=QRegularExpression(R"re(\bTABLESPACE\s*=\s*['"`]([^'"`]+)['"`])re",
        QRegularExpression::CaseInsensitiveOption).match(table.rawSql).captured(1);
    const auto comment=QRegularExpression(R"re(\bCOMMENT\s*=\s*'((?:''|[^'])*)')re",
        QRegularExpression::CaseInsensitiveOption).match(table.rawSql);
    table.comment=comment.captured(1).replace("''","'");
    const auto columns=design::read(db,"SHOW FULL COLUMNS FROM "+name,cancel);
    for (const auto& row:columns.rows) {
        const auto cell=[&](const QString& column) {
            for (qsizetype i=0;i<columns.columns.size();++i)
                if (columns.columns[i].compare(column,Qt::CaseInsensitive)==0) return row.value(i);
            return QVariant{};
        };
        const auto value=[&](const QString& column) {return cell(column).toString();};
        TableColumn field;
        field.name=field.originalName=value("Field");
        field.type=value("Type");
        field.nullable=value("Null").compare("YES",Qt::CaseInsensitive)==0;
        field.comment=value("Comment");
        field.attributes=value("Extra");
        field.autoIncrement=field.attributes.contains("auto_increment",Qt::CaseInsensitive);
        if (!field.attributes.isEmpty()) field.protectedReason="此字段含 GBase 存储专用属性。";
        const auto fallback=cell("Default");
        if (fallback.isValid() && !fallback.isNull()) {
            static const QRegularExpression numericType(R"(^(?:TINYINT|SMALLINT|MEDIUMINT|INT|INTEGER|BIGINT|DECIMAL|NUMERIC|DOUBLE|FLOAT|REAL)\b)",QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression numericLiteral(R"(^[+-]?[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?$)");
            static const QRegularExpression timestampType(R"(^(?:DATETIME|TIMESTAMP)\b)",QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression timestampDefault(R"(^CURRENT_TIMESTAMP(?:\([0-6]?\))?$)",QRegularExpression::CaseInsensitiveOption);
            const auto text=fallback.toString();
            const bool expression=(numericType.match(field.type).hasMatch() && numericLiteral.match(text).hasMatch()) ||
                (timestampType.match(field.type).hasMatch() && timestampDefault.match(text).hasMatch());
            field.defaultExpression=expression?text:olapString(text);
        }
        if (field.name.isEmpty() || field.type.isEmpty()) fail("字段目录缺少名称或类型。");
        table.columns<<field;
    }
    if (table.columns.isEmpty()) fail("未读到 GBase 8a 字段目录。");
    if (node.kind=="table" && table.engine=="EXPRESS") {
        const auto fullDefinition=gbaseFullTableDdl(db,p,node,cancel);
        const auto primary=gbaseEnforcedPrimaryKey(fullDefinition);
        if (!primary.isEmpty()) {
            table.primaryKeyName="PRIMARY";
            for (auto& column:table.columns) column.primaryKey=primary.indexOf(column.name)+1;
        }
        table.node.key=gbaseDdlIdentity(db,fullDefinition,cancel);
        table.node.tableProperties["gbaseEnforcedPrimaryKey"]=!primary.isEmpty();
        table.node.tableProperties["gbaseWritable"]=!primary.isEmpty() && !table.node.key.isEmpty();
    }
    if (details && node.kind=="table") {
        QMap<QString,QMap<int,QString>> fields;
        QMap<QString,TableObject> objects;
        const auto indexes=design::read(db,"SHOW INDEX FROM "+name,cancel);
        for (const auto& row:indexes.rows) {
            const auto value=[&](const QString& column) {
                for (qsizetype i=0;i<indexes.columns.size();++i)
                    if (indexes.columns[i].compare(column,Qt::CaseInsensitive)==0) return row.value(i).toString();
                return QString{};
            };
            const auto key=value("Key_name");
            const auto field=value("Column_name");
            const auto position=value("Seq_in_index").toInt();
            if (key.isEmpty() || field.isEmpty() || position<1) fail("GBase 8a 索引目录不完整。");
            if (key.compare("PRIMARY",Qt::CaseInsensitive)==0) {
                table.primaryKeyName=key;
                for (auto& column:table.columns)
                    if (column.name==field) column.primaryKey=position;
                continue;
            }
            auto& item=objects[key];
            item.name=item.originalName=key;
            item.method=value("Index_type").toUpper();
            item.unique=value("Non_unique")=="0";
            if (!QStringList{"GLOBAL HASH","HASH","LOCAL HASH"}.contains(item.method) || item.unique ||
                !value("Sub_part").isEmpty())
                item.protectedReason="此索引需要通过 GBase 8a 原生 SQL 管理。";
            fields[key][position]=field;
        }
        for (auto item:objects) {
            item.expression=formatIdentifierList(fields.value(item.name).values(),p.driver);
            table.objects<<item;
        }
    }
    table.detailsLoaded=details;
    table.exists=true;
    return table;
}

QStringList gbaseTableChanges(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after) {
    const auto relation=analyticalJdbcName(p,after.node);
    const auto alter="ALTER TABLE "+relation+" ";
    QSet<QString> names;
    for (const auto& field:after.columns) {
        const auto name=field.name.toCaseFolded();
        if (names.contains(name)) fail("字段名称不能重复。");
        names.insert(name);
    }
    const auto namesForPrimary=[](const TableDefinition& table) {
        QStringList result;
        for (const auto index:primaryKeyColumns(table)) result<<table.columns[index].name;
        return result;
    };
    const auto previous=namesForPrimary(before), desired=namesForPrimary(after);
    if (previous!=desired && std::any_of(before.columns.cbegin(),before.columns.cend(),[](const auto& col) {return col.autoIncrement;}))
        fail("GBase 8a 自增主键不能通过此操作删除或替换。");
    if (desired.size()>10) fail("GBase 8a 的联合主键至多包含 10 列。");
    for (const auto index:primaryKeyColumns(after)) {
        const auto& col=after.columns[index];
        static const QSet<QString> pkTypes{"TINYINT","SMALLINT","INT","INTEGER","BIGINT","DECIMAL","NUMERIC","VARCHAR","DATE","DATETIME","TIME"};
        if (col.nullable || !pkTypes.contains(col.type.section('(',0,0).trimmed().toUpper()))
            fail("GBase 8a 主键要求使用支持类型且不可为空："+col.name);
    }
    const auto key="PRIMARY KEY ("+formatIdentifierList(desired,p.driver)+")";
    QStringList sql;
    if (!before.exists) {
        QStringList columns;
        for (const auto& field:after.columns) columns<<gbaseColumn(field);
        if (!desired.isEmpty()) columns<<key+" USING HASH GLOBAL";
        auto create="CREATE TABLE "+relation+" (\n    "+columns.join(",\n    ")+"\n) ENGINE=EXPRESS";
        if (!desired.isEmpty()) create+=" DISTRIBUTED BY ("+olapString(desired.front())+")";
        if (!after.comment.isEmpty()) create+=" COMMENT="+olapString(after.comment);
        if (!after.tablespace.isEmpty()) create+=" TABLESPACE="+olapString(after.tablespace);
        sql<<create;
    } else {
        if (before.engine!="EXPRESS" || relation!=analyticalJdbcName(p,before.node))
            fail("该工作台只修改原 EXPRESS 表。");
        if (before.tablespace!=after.tablespace) fail("已有表的表空间需要原生迁移。");
        if (previous!=desired && !previous.isEmpty()) sql<<alter+"DROP PRIMARY KEY";
        for (const auto& original:before.objects) {
            const auto desired=std::find_if(after.objects.cbegin(),after.objects.cend(),
                [&](const auto& current){return current.originalName==original.name;});
            if (desired!=after.objects.cend() && *desired==original) continue;
            if (!original.protectedReason.isEmpty()) fail(original.protectedReason);
            sql<<"DROP INDEX "+quoteIdentifier(original.name,p.driver)+" ON "+relation;
        }
        for (const auto& original:before.columns) {
            const auto desired=std::find_if(after.columns.cbegin(),after.columns.cend(),
                [&](const auto& current){return current.originalName==original.name;});
            if (desired!=after.columns.cend()) {
                auto current=*desired;
                current.primaryKey=original.primaryKey;
                if (current==original) continue;
            }
            if (!original.protectedReason.isEmpty() || original.primaryKey)
                fail("存储引擎专用字段和主键需使用原生 SQL。");
            const auto name=quoteIdentifier(original.name,p.driver);
            if (desired==after.columns.cend()) {sql<<alter+"DROP COLUMN "+name;continue;}
            if (desired->type!=original.type && !(original.type.startsWith("varchar(",Qt::CaseInsensitive) &&
                desired->type.startsWith("varchar(",Qt::CaseInsensitive)))
                fail("当前入口仅允许修改 VARCHAR 长度。其他类型调整请用原生迁移流程。");
            sql<<alter+"CHANGE COLUMN "+name+" "+gbaseColumn(*desired);
        }
        for (const auto& field:after.columns)
            if (field.originalName.isEmpty()) sql<<alter+"ADD COLUMN "+gbaseColumn(field);
        if (previous!=desired && !desired.isEmpty()) sql<<alter+"ADD "+key;
        if (before.comment!=after.comment) sql<<alter+"COMMENT="+olapString(after.comment);
    }
    for (const auto& index:after.objects)
        if (std::none_of(before.objects.cbegin(),before.objects.cend(),[&](const auto& original){return original==index;}))
            sql<<gbaseIndex(index,after,relation);
    return sql;
}
}

namespace {
// SHOW TABLE preserves the reference qualifiers and the CHECK text that JDBC metadata omits.
void readTeradataConstraints(TableDefinition& table) {
    const auto tokens=design::tokens(table.rawSql,K::Teradata);
    const auto is=[&](qsizetype i,const char* word) {
        return tokens.value(i).kind==sql::TokenKind::Word &&
            tokens.value(i).text.compare(QLatin1String(word),Qt::CaseInsensitive)==0;
    };
    const auto identifier=[&](qsizetype i) {
        const auto token=tokens.value(i);
        if (token.kind!=sql::TokenKind::Identifier && token.kind!=sql::TokenKind::Word)
            fail("Teradata 约束目录中的名称不完整。");
        return design::unquote(token.text);
    };
    const auto inner=[&](qsizetype& at) {
        if (tokens.value(at).text!="(") return QString{};
        const auto begin=tokens[at++].end;
        for (int depth=1;at<tokens.size();++at) {
            if (tokens[at].text=="(") ++depth;
            if (tokens[at].text==")" && --depth==0)
                return design::slice(table.rawSql,begin,tokens[at++].begin);
        }
        fail("Teradata 约束定义的括号未闭合。");
    };
    for (qsizetype i=0;i<tokens.size();++i) {
        if (!is(i,"CONSTRAINT")) continue;
        const bool check=is(i+2,"CHECK");
        const bool foreign=is(i+2,"FOREIGN") && is(i+3,"KEY");
        if (!check && !foreign) continue;
        TableObject object;
        object.name=object.originalName=identifier(i+1);
        object.kind=check?TableObjectKind::Check:TableObjectKind::ForeignKey;
        auto at=i+(check?3:4);
        if (check) {
            object.expression=inner(at);
            if (object.expression.trimmed().isEmpty()) fail("Teradata 未返回 CHECK 表达式。");
        } else {
            object.columns=parseIdentifierList(inner(at),K::Teradata);
            if (!is(at++,"REFERENCES")) fail("Teradata 未返回外键引用表。");
            if (is(at,"WITH")) {
                const bool unchecked=is(at+1,"NO");
                at+=unchecked?2:1;
                if (!is(at,"CHECK") || !is(at+1,"OPTION")) fail("无法识别 Teradata 外键检查模式。");
                object.method=unchecked?"WITH NO CHECK OPTION":"WITH CHECK OPTION";
                object.enabled=!unchecked;
                at+=2;
            }
            object.referenceSchema=table.node.database;
            object.referenceTable=identifier(at++);
            if (tokens.value(at).text==".") {
                object.referenceSchema=object.referenceTable;
                object.referenceTable=identifier(++at);
                ++at;
            }
            const auto columns=inner(at);
            if (!columns.isEmpty()) object.referenceColumns=parseIdentifierList(columns,K::Teradata);
            if (object.referenceColumns.size()!=object.columns.size())
                object.protectedReason="此外键依赖隐式引用列，请通过原生 SQL 管理。";
        }
        table.objects<<object;
        i=at-1;
    }
}

void readTeradataIndexes(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto rows=db.executeBound(
        "SELECT IndexNumber,IndexType,IndexName,ColumnName,UniqueFlag FROM DBC.IndicesVX "
        "WHERE DatabaseName=? AND TableName=? ORDER BY IndexNumber,ColumnPosition",
        {table.node.database,table.node.object},{4096,2*1024*1024,4096},cancel);
    if (rows.cancelled || cancel->load()) fail("读取已停止。");
    if (!rows.error.isEmpty()) fail(rows.error);
    if (rows.truncated || rows.cellTruncated) fail("Teradata 未返回全部索引列。");
    QMap<int,TableObject> indexes;
    for (const auto& row:rows.rows) {
        const auto position=row.value(0).toInt();
        const auto type=row.value(1).toString();
        const auto column=row.value(3).toString();
        if (column.isEmpty() || type.isEmpty()) fail("Teradata 索引目录不完整。");
        if (type=="K" || type=="I") continue;
        auto& index=indexes[position];
        if (index.name.isEmpty()) {
            const auto name=row.value(2).toString();
            index.name=index.originalName=name.isEmpty() ? QString("索引 %1").arg(position) : name;
            index.unique=row.value(4).toString()=="Y";
            index.method=(type=="S"?"SECONDARY":type);
            index.tablespaceMovable=false;
            if (type!="S" || name.isEmpty())
                index.protectedReason="此索引由原生约束或存储布局管理。";
        }
        index.columns<<column;
    }
    for (auto index:indexes) {
        index.expression=formatIdentifierList(index.columns,K::Teradata);
        table.objects<<std::move(index);
    }
}
}

QString gbaseWritableTableId(Database& db,const CatalogNode& node,const Cancellation& cancel,bool requirePrimaryKey) {
    if (node.kind!="table" || node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(K::GBase8a,node))
        return {};
    ConnectionProfile profile;
    profile.driver=K::GBase8a;
    const auto ddl=gbaseFullTableDdl(db,profile,node,cancel);
    if (requirePrimaryKey && gbaseEnforcedPrimaryKey(ddl).isEmpty()) return {};
    return gbaseDdlIdentity(db,ddl,cancel);
}

QString gbaseSessionVirtualCluster(Database& db,const Cancellation& cancel) {
    const auto active=design::read(db,"SELECT VC()",cancel);
    if (active.rows.size()!=1 || active.rows.front().isEmpty())
        fail("无法确认当前 GBase 8a 虚拟集群。");
    const auto id=active.rows.front().value(0).toString();
    if (id.isEmpty()) return {};
    const auto clusters=design::read(db,"SHOW VCS",cancel);
    for (const auto& row:clusters.rows)
        if ((row.value(0).toString()==id || row.value(1).toString()==id) && !row.value(1).toString().isEmpty())
            return row.value(1).toString();
    fail("当前 GBase 8a 虚拟集群未出现在可见目录。");
}

namespace {
QString gbaseVirtualClusterId(Database& db,const Cancellation& cancel) {
    const auto result=design::read(db,"SELECT COALESCE(VC(),'')",cancel);
    if (result.rows.size()!=1 || result.rows.front().size()!=1 || result.rows.front().front().isNull())
        fail("无法确认当前 GBase 8a 虚拟集群。");
    return result.rows.front().front().toString();
}
void validateGbaseMaterializedScope(const CatalogNode& node) {
    if (node.database.isEmpty() || isSystemCatalogNode(K::GBase8a,node))
        fail("请选择 GBase 8a 用户数据库中的物化视图。");
}
}

bool gbaseMaterializedViewsEnabled(Database& db,const Cancellation& cancel) {
    const auto result=db.execute("SHOW GLOBAL VARIABLES LIKE 'gcluster_enable_mview'",{2,8192,1024},cancel);
    const auto row=result.rows.value(0);
    const auto value=row.value(1).toString().trimmed().toUpper();
    bool numeric=false;
    const auto flag=value.toInt(&numeric);
    return !result.cancelled && !cancel->load() && result.error.isEmpty() && !result.truncated &&
        !result.cellTruncated && result.rows.size()==1 &&
        row.value(0).toString().compare("gcluster_enable_mview",Qt::CaseInsensitive)==0 &&
        (value=="ON" || value=="TRUE" || (numeric && flag!=0));
}

namespace {
QString checkedGbaseMaterializedCluster(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    validateGbaseMaterializedScope(node);
    if (!gbaseMaterializedViewsEnabled(db,cancel))
        fail("请在已启用物化视图的 GBase 8a 集群上操作。");
    const auto clusterId=gbaseVirtualClusterId(db,cancel);
    if (node.tableProperties.contains("gbaseMaterializedClusterId") &&
        node.tableProperties.value("gbaseMaterializedClusterId").toString()!=clusterId)
        fail("GBase 8a 当前虚拟集群与所选物化视图不一致，请刷新目录。");
    return clusterId;
}
}

void verifyGbaseMaterializedScope(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    checkedGbaseMaterializedCluster(db,node,cancel);
}

CatalogResult readGbaseMaterializedViews(Database& db,const CatalogNode& scope,const Cancellation& cancel) {
    const auto id=checkedGbaseMaterializedCluster(db,scope,cancel);
    const auto result=db.executeBound("SELECT view_id,view_name,mview_refresh_mode,mview_refresh_time "
        "FROM gclusterdb.view_status WHERE vc_id=? AND db_name=? ORDER BY view_name",
        {id,scope.database},{10000,8*1024*1024,8192},cancel);
    CatalogResult directory;
    directory.cancelled=result.cancelled || cancel->load();
    directory.truncated=result.truncated || result.cellTruncated;
    if (directory.cancelled || directory.truncated) return directory;
    if (!result.error.isEmpty()) {
        // The server creates the catalog on its first materialized view creation.
        const auto missing=result.error.contains("gclusterdb.view_status",Qt::CaseInsensitive) &&
            (result.error.contains("doesn't exist",Qt::CaseInsensitive) ||
             result.error.contains("does not exist",Qt::CaseInsensitive));
        if (!missing) directory.error=result.error;
        return directory;
    }
    QSet<QString> names;
    for (const auto& row:result.rows) {
        bool validId=false;
        const auto viewId=row.value(0).toLongLong(&validId);
        const auto name=row.value(1).toString();
        if (row.size()!=4 || !validId || viewId<0 || name.isEmpty() || names.contains(name)) {
            directory.nodes.clear();
            directory.error="GBase 8a 物化视图目录返回不完整或对象不唯一。";
            return directory;
        }
        names.insert(name);
        if (scope.kind=="materializedView" && scope.object!=name) continue;
        auto node=scope;
        node.name=node.object=name;
        node.kind="materializedView";
        node.key=QString::number(viewId);
        node.expandable=true;
        node.detail="物化视图";
        node.tableProperties["gbaseMaterializedClusterId"]=id;
        node.tableProperties["gbaseMaterializedRefreshMode"]=row[2].toString();
        node.tableProperties["gbaseMaterializedRefreshTime"]=row[3].toString();
        directory.nodes<<std::move(node);
    }
    return directory;
}

SourceDefinition readGbaseMaterializedView(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                           const Cancellation& cancel) {
    const auto directory=readGbaseMaterializedViews(db,node,cancel);
    if (directory.cancelled) fail("操作已停止。");
    if (!directory.error.isEmpty()) fail(directory.error);
    if (directory.truncated || directory.nodes.size()!=1 ||
        (!node.key.isEmpty() && directory.nodes.front().key!=node.key))
        fail("GBase 8a 物化视图身份已变化，请刷新目录。");
    const auto ddl=db.executeDefinition("SHOW CREATE VIEW "+analyticalJdbcName(profile,node),
        {2,4*1024*1024,2*1024*1024},cancel);
    if (ddl.cancelled || cancel->load()) fail("操作已停止。");
    if (!ddl.error.isEmpty()) fail(ddl.error);
    int definitionColumn=-1;
    for (int index=0;index<ddl.columns.size();++index) {
        if (ddl.columns[index].compare("Create View",Qt::CaseInsensitive)==0 ||
            ddl.columns[index].compare("Create Materialized View",Qt::CaseInsensitive)==0)
            definitionColumn=index;
    }
    if (ddl.truncated || ddl.cellTruncated || ddl.rows.size()!=1 || definitionColumn<0)
        fail("GBase 8a 未返回完整物化视图定义。");
    SourceDefinition definition;
    definition.node=directory.nodes.front();
    definition.sql=ddl.rows.front().value(definitionColumn).toString().trimmed();
    std::string error;
    if (!definition.sql.startsWith("CREATE MATERIALIZED VIEW ",Qt::CaseInsensitive) ||
        !sql::isSingleStatement(definition.sql.toStdString(),sql::Dialect::MySQL,error))
        fail("服务端未返回可重放的 CREATE MATERIALIZED VIEW 定义。");
    definition.exists=true;
    definition.creationContext["readOnlyDefinition"]=true;
    definition.creationContext["readOnlyReason"]="GBase 8a 物化视图可另存新版。服务器限制已有物化视图的 ALTER。";
    return definition;
}

QString gbaseMaterializedViewTemplate(const ConnectionProfile& profile,const CatalogNode& node) {
    validateGbaseMaterializedScope(node);
    return "CREATE MATERIALIZED VIEW "+analyticalJdbcName(profile,node)+"\nREFRESH COMPLETE ON DEMAND AS\n"
        "SELECT * FROM "+quoteIdentifier(node.database,K::GBase8a)+".`source_table`;";
}

QString gbaseMaterializedViewCommand(const ConnectionProfile& profile,const CatalogNode& node,bool refresh) {
    validateGbaseMaterializedScope(node);
    if (profile.readOnly || profile.http.enabled || node.kind!="materializedView" || node.key.isEmpty())
        fail("请选择可写会话中已确认身份的 GBase 8a 物化视图。");
    return QString(refresh ? "REFRESH VIEW " : "DROP VIEW ")+analyticalJdbcName(profile,node);
}

bool gbaseStandardTransactions(Database& db,const Cancellation& cancel) {
    const auto result=db.execute("SHOW VARIABLES LIKE 'gcluster_transaction_disable'",{2,8192,1024},cancel);
    if (result.cancelled || result.truncated || result.cellTruncated || !result.error.isEmpty() || result.rows.size()!=1)
        return false;
    const auto& row=result.rows.front();
    return row.value(0).toString().compare("gcluster_transaction_disable",Qt::CaseInsensitive)==0 &&
        QStringList{"0","OFF","FALSE"}.contains(row.value(1).toString().trimmed().toUpper());
}

void setGbaseBackslashEscaping(Database& db,const Cancellation& cancel) {
    const auto result=design::read(db,"SELECT @@SESSION.sql_mode",cancel);
    if (result.rows.size()!=1 || result.rows.front().value(0).isNull())
        fail("无法读取 GBase 8a 会话的 SQL 模式。");
    auto modes=result.rows.front().value(0).toString().simplified().toUpper().split(',',Qt::SkipEmptyParts);
    if (!modes.removeAll("NO_BACKSLASH_ESCAPES")) return;
    const auto mode=modes.join(',');
    if (!QRegularExpression(R"(^[A-Z0-9_, ]{0,1024}$)").match(mode).hasMatch())
        fail("无法调整 GBase 8a 会话的 SQL 模式。");
    design::read(db,"SET SESSION sql_mode='"+mode+"'",cancel);
}

bool gbaseScalarColumn(const TableColumn& column) {
    const auto type=column.type.section('(',0,0).simplified().toUpper().remove(" UNSIGNED");
    static const QSet<QString> scalar{"TINYINT","SMALLINT","MEDIUMINT","INT","INTEGER","BIGINT","DECIMAL","NUMERIC",
        "DOUBLE","FLOAT","REAL","CHAR","VARCHAR","DATE","DATETIME","TIME","TIMESTAMP"};
    return scalar.contains(type);
}

TableDefinition readAnalyticalJdbcTable(Database& db,const ConnectionProfile& p,const CatalogNode& node,
                                        const Cancellation& cancel,bool details) {
    if (node.kind!="table" && node.kind!="view") fail("请选择表或视图。");
    analyticalJdbcName(p,node);
    if (p.driver==K::GBase8a) return readGBaseTable(db,p,node,cancel,details);
    if (p.driver==K::Phoenix) return readPhoenixTable(db,p,node,cancel,details);
    auto lookup=node;
    if (p.driver==K::Teradata) lookup.schema=node.database;
    auto table=readJdbcTable(db,lookup,cancel,node.kind=="table",p.driver==K::Vertica);
    table.node=node;
    if (p.driver==K::Teradata && node.kind=="table") {
        table.node.key=teradataWritableTableId(db,node,cancel);
        table.node.tableProperties["teradataWritable"]=!table.node.key.isEmpty();
    }
    if (p.driver==K::Vertica && node.kind=="table") {
        table.node.key=verticaWritableTableId(db,node,cancel);
        table.node.tableProperties["verticaWritable"]=!table.node.key.isEmpty();
    }
    if (p.driver==K::Exasol && node.kind=="table") {
        table.node.key=exasolWritableTableId(db,node,cancel);
        table.node.tableProperties["exasolWritable"]=!table.node.key.isEmpty();
    }
    if (details && p.driver==K::Exasol && node.kind=="table") {
        const auto schema=design::lit(node.schema,p.driver);
        const auto relation=design::lit(node.object,p.driver);
        const auto info=design::read(db,"SELECT table_comment,table_is_virtual FROM EXA_ALL_TABLES WHERE table_schema="+
            schema+" AND table_name="+relation,cancel);
        if (info.rows.size()!=1 || info.rows.front().value(1).toBool())
            fail("请选择 Exasol 本地用户表。");
        table.comment=info.rows.front().value(0).toString();
        const auto keys=design::read(db,"SELECT c.constraint_name,c.column_name,c.referenced_schema,c.referenced_table,"
            "c.referenced_column,k.constraint_enabled FROM EXA_ALL_CONSTRAINT_COLUMNS c JOIN EXA_ALL_CONSTRAINTS k "
            "ON k.constraint_schema=c.constraint_schema AND k.constraint_table=c.constraint_table AND k.constraint_name=c.constraint_name "
            "WHERE c.constraint_type='FOREIGN KEY' AND c.constraint_schema="+schema+" AND c.constraint_table="+relation+
            " ORDER BY c.constraint_name,c.ordinal_position",cancel);
        for (const auto& row:keys.rows) {
            const auto name=row.value(0).toString();
            if (table.objects.isEmpty() || table.objects.last().name!=name) {
                TableObject key;
                key.kind=TableObjectKind::ForeignKey;
                key.name=key.originalName=name;
                key.referenceSchema=row.value(2).toString();
                key.referenceTable=row.value(3).toString();
                key.enabled=row.value(5).toBool();
                table.objects<<key;
            }
            table.objects.last().columns<<row.value(1).toString();
            table.objects.last().referenceColumns<<row.value(4).toString();
        }
        const auto placement=design::read(db,"SELECT column_name,column_is_distribution_key,column_partition_key_ordinal_position "
            "FROM EXA_ALL_COLUMNS WHERE column_schema="+schema+" AND column_table="+relation+
            " ORDER BY column_ordinal_position",cancel);
        QStringList distribution;
        QMap<int,QString> partition;
        for (const auto& row:placement.rows) {
            const auto field=row.value(0).toString();
            if (row.value(1).toBool()) distribution<<field;
            if (!row.value(2).isNull()) partition.insert(row.value(2).toInt(),field);
        }
        table.node.tableProperties["exasolDistribution"]=distribution;
        table.node.tableProperties["exasolPartition"]=QStringList(partition.values());
    }
    if (details && p.driver==K::Teradata && node.kind=="table") {
        const auto raw=design::read(db,analyticalJdbcDefinitionSql(p,node),cancel);
        for (const auto& row:raw.rows) table.rawSql+=row.value(0).toString();
        if (table.rawSql.isEmpty()) fail("未读取到 Teradata 表定义。");
        readTeradataConstraints(table);
        readTeradataIndexes(db,table,cancel);
    }
    if (details && p.driver==K::Vertica && node.kind=="table") {
        table.rawSql=design::read(db,analyticalJdbcDefinitionSql(p,node),cancel).rows.value(0).value(0).toString();
        if (table.rawSql.trimmed().isEmpty()) fail("服务器未返回表的定义。");
        const auto scope=" WHERE table_schema="+design::lit(node.schema,p.driver)+" AND table_name="+design::lit(node.object,p.driver);
        const auto keys=design::read(db,"SELECT constraint_name,column_name,reference_table_schema,reference_table_name,"
            "reference_column_name FROM v_catalog.foreign_keys"+scope+" ORDER BY constraint_name,CAST(ordinal_position AS INT)",cancel);
        for (const auto& row:keys.rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) fail("外键目录不完整。");
            if (table.objects.isEmpty() || table.objects.last().name!=name) {
                TableObject key;
                key.kind=TableObjectKind::ForeignKey;
                key.name=key.originalName=name;
                key.referenceSchema=row.value(2).toString();
                key.referenceTable=row.value(3).toString();
                table.objects<<key;
            }
            table.objects.last().columns<<row.value(1).toString();
            table.objects.last().referenceColumns<<row.value(4).toString();
        }
        const auto tokens=design::tokens(table.rawSql,p.driver);
        for (qsizetype i=0;i+3<tokens.size();++i) {
            if (tokens[i].text.compare("CONSTRAINT",Qt::CaseInsensitive)!=0 ||
                tokens[i+2].text.compare("CHECK",Qt::CaseInsensitive)!=0 || tokens[i+3].text!="(") continue;
            qsizetype end=i+4;
            int depth=1;
            for (;end<tokens.size();++end) {
                if (tokens[end].text=="(") ++depth;
                if (tokens[end].text==")" && --depth==0) break;
            }
            if (end>=tokens.size()) fail("CHECK 定义未闭合。");
            TableObject check;
            check.kind=TableObjectKind::Check;
            check.name=check.originalName=design::unquote(tokens[i+1].text);
            check.expression=design::slice(table.rawSql,tokens[i+3].end,tokens[end].begin);
            check.enabled=end+1==tokens.size() || tokens[end+1].text.compare("DISABLED",Qt::CaseInsensitive)!=0;
            table.objects<<check;
            i=end;
        }
        table.comment=design::read(db,"SELECT comment FROM v_catalog.comments WHERE object_type='TABLE' AND object_schema="+
            design::lit(node.schema,p.driver)+" AND object_name="+design::lit(node.object,p.driver),cancel).rows.value(0).value(0).toString();
    }
    table.detailsLoaded=details;
    return table;
}

bool phoenixGlobalSession(Database& db,const Cancellation& cancel) {
    const auto scope=db.jdbcMetadata(JdbcMetadata::CurrentCatalog,{},{},{2,8192,1024},cancel);
    return !cancel->load() && !scope.cancelled && !scope.truncated && !scope.cellTruncated &&
        scope.error.isEmpty() && (scope.rows.isEmpty() ||
            (scope.rows.size()==1 && scope.rows.front().size()==1 && scope.rows.front().value(0).toString().isEmpty()));
}

QString phoenixNativeDdl(Database& db,const ConnectionProfile& profile,const CatalogNode& node,const Cancellation& cancel) {
    if (profile.driver!=K::Phoenix ||
        (node.kind!="table" && node.kind!="view" && node.kind!="index"))
        fail("请选择 Phoenix 表、视图或索引。");
    const auto result=db.executeDefinition("SHOW CREATE TABLE "+analyticalJdbcName(profile,node),
        {2,4*1024*1024,1024*1024},cancel);
    if (cancel->load() || result.cancelled) fail("读取 Phoenix 定义已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    const auto sql=result.rows.value(0).value(0).toString().trimmed();
    if (result.truncated || result.cellTruncated || result.rows.size()!=1 || sql.isEmpty())
        fail("服务器未返回完整的 Phoenix 建表定义。");
    const auto tokens=design::tokens(sql,K::Phoenix);
    const auto type=node.kind.toUpper();
    if (tokens.value(0).text.compare("CREATE",Qt::CaseInsensitive)!=0 ||
        (tokens.value(1).text.compare(type,Qt::CaseInsensitive)!=0 &&
         !(node.kind=="index" && tokens.value(1).text.compare("LOCAL",Qt::CaseInsensitive)==0 &&
           tokens.value(2).text.compare("INDEX",Qt::CaseInsensitive)==0)))
        fail("Phoenix 返回了与对象类型不一致的定义。");
    return sql;
}

QString phoenixWritableTableId(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    if (node.kind!="table" || node.object.isEmpty() || isSystemCatalogNode(K::Phoenix,node) ||
        !phoenixGlobalSession(db,cancel))
        return {};
    const auto header=db.executeDefinition(
        "SELECT TABLE_SEQ_NUM,LAST_DDL_TIMESTAMP,TRANSACTION_PROVIDER,IMMUTABLE_ROWS,MULTI_TENANT,DISABLE_WAL "
        "FROM SYSTEM.CATALOG WHERE "+phoenixCatalogPredicate(node)+" AND TENANT_ID IS NULL AND TABLE_TYPE='u'",
        {2,8192,1024},cancel);
    if (cancel->load() || header.cancelled || header.truncated || header.cellTruncated ||
        !header.error.isEmpty() || header.rows.size()!=1) return {};
    const auto& row=header.rows.front();
    const auto sequence=row.value(0);
    const auto changed=row.value(1).toLongLong();
    // Provider 2 is Omid. Buffered writes on ordinary Phoenix tables do
    // not provide atomic rollback once a multi-row batch starts committing.
    if (sequence.isNull() || changed<=0 || row.value(2).toInt()!=2 || row.value(3).toBool() ||
        row.value(4).toBool() || row.value(5).toBool()) return {};
    const auto rowTimestamp=db.executeDefinition(
        "SELECT COLUMN_NAME FROM SYSTEM.CATALOG WHERE "+phoenixSchemaPredicate(node.schema)+
        " AND TABLE_NAME="+phoenixLiteral(node.object)+
        " AND TENANT_ID IS NULL AND COLUMN_NAME IS NOT NULL AND IS_ROW_TIMESTAMP=TRUE",
        {2,8192,1024},cancel);
    if (cancel->load() || rowTimestamp.cancelled || rowTimestamp.truncated || rowTimestamp.cellTruncated ||
        !rowTimestamp.error.isEmpty() || !rowTimestamp.rows.isEmpty()) return {};
    return QString::number(changed)+"/"+sequence.toString();
}

bool phoenixScalarColumn(const TableColumn& column) {
    static const QRegularExpression scalar(R"(^[A-Z_]+(?:\([0-9]+(?:,\s*[0-9]+)?\))?$)");
    static const QSet<QString> types{"CHAR","VARCHAR","BOOLEAN","TINYINT","SMALLINT","INTEGER","BIGINT","DECIMAL",
        "FLOAT","DOUBLE","UNSIGNED_TINYINT","UNSIGNED_SMALLINT","UNSIGNED_INT","UNSIGNED_LONG",
        "UNSIGNED_FLOAT","UNSIGNED_DOUBLE","DATE","TIME","TIMESTAMP","UNSIGNED_DATE","UNSIGNED_TIME","UNSIGNED_TIMESTAMP",
        "BINARY","VARBINARY"};
    const auto type=column.type.trimmed().toUpper();
    return scalar.match(type).hasMatch() && types.contains(type.section('(',0,0));
}

QString phoenixColumnName(const TableColumn& column) {
    return (column.attributes.isEmpty()?QString{}:quoteIdentifier(column.attributes,K::Phoenix)+".")+
        quoteIdentifier(column.name,K::Phoenix);
}

QString phoenixLiteral(QString value) {
    if (value.contains(QChar::Null)) fail("Phoenix SQL 文本不能含空字符。");
    value.replace("\\","\\\\").replace("'","''");
    return "'"+value+"'";
}

QString phoenixScalarSql(const QVariant& value,const QString& type) {
    if (!value.isValid() || value.isNull()) return "NULL";
    if (type.contains("ARRAY",Qt::CaseInsensitive))
        fail("Phoenix 数组字段请使用原生加载或导出工具。");
    const auto base=type.section('(',0,0).trimmed().toUpper();
    if (base=="BINARY" || base=="VARBINARY") {
        if (value.userType()==QMetaType::QByteArray)
            return "X'"+QString::fromLatin1(value.toByteArray().toHex())+"'";
        auto hex=value.toString().trimmed();
        if (hex.startsWith("0x",Qt::CaseInsensitive)) hex.remove(0,2);
        static const QRegularExpression bytes(R"(^(?:[0-9A-Fa-f]{2})*$)");
        if (!bytes.match(hex).hasMatch()) fail("Phoenix 二进制值请输入合法的十六进制。");
        return "X'"+hex+"'";
    }
    if (value.userType()==QMetaType::QByteArray) fail("Phoenix 字段类型与二进制值不一致。");
    auto text=value.toString();
    if (text.contains(QChar::Null)) fail("SQL 文本值不能含空字符。");
    if (base=="CHAR" || base=="VARCHAR") return phoenixLiteral(text);
    const auto temporal=base.startsWith("UNSIGNED_")?base.mid(9):base;
    if (QStringList{"DATE","TIME","TIMESTAMP"}.contains(temporal)) {
        if (text.size()>10 && text[10]=='T') text[10]=' ';
        static const QRegularExpression date(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}(?: [0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?)?$)");
        static const QRegularExpression time(R"(^[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?$)");
        if (temporal=="TIME" && time.match(text).hasMatch()) text.prepend("1970-01-01 ");
        if (!date.match(text).hasMatch()) fail("Phoenix 日期时间值需要使用 ISO 日期或时间。");
        return base+" "+phoenixLiteral(text);
    }
    if (base=="BOOLEAN") {
        if (text=="1" || text.compare("true",Qt::CaseInsensitive)==0) return "TRUE";
        if (text=="0" || text.compare("false",Qt::CaseInsensitive)==0) return "FALSE";
        fail("Phoenix BOOLEAN 值无效。");
    }
    static const QSet<QString> numeric{"TINYINT","SMALLINT","INT","INTEGER","BIGINT","DECIMAL","NUMERIC","FLOAT","DOUBLE",
        "UNSIGNED_TINYINT","UNSIGNED_SMALLINT","UNSIGNED_INT","UNSIGNED_LONG","UNSIGNED_FLOAT","UNSIGNED_DOUBLE"};
    static const QRegularExpression number(R"(^[+-]?[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?$)");
    if (numeric.contains(base)) {
        if (!number.match(text).hasMatch()) fail("Phoenix 数字格式无效。");
        return text;
    }
    fail("该 Phoenix 数据类型无法无损转换为 SQL。");
}

QString phoenixKeyPredicate(const TableDefinition& table,const QVector<QVariant>& values) {
    if (values.size()!=table.columns.size()) fail("Phoenix 记录缺少行键。");
    QStringList parts;
    bool nonNull=false;
    for (const auto index:primaryKeyColumns(table)) {
        const auto& column=table.columns[index];
        const auto& value=values[index];
        const auto name=phoenixColumnName(column);
        if (value.isNull()) {
            if (!column.nullable) fail("Phoenix 行键包含空的必填字段："+column.name);
            parts<<name+" IS NULL";
        } else {
            if (value.toString().isEmpty()) fail("Phoenix 行键不能使用空字符串："+column.name);
            parts<<name+" = "+phoenixScalarSql(value,column.type);
            nonNull=true;
        }
    }
    if (parts.isEmpty() || !nonNull) fail("Phoenix 记录需要至少一个非空行键值。");
    return parts.join(" AND ");
}

void requirePhoenixNewRow(Database& db,const ConnectionProfile& profile,const TableDefinition& table,
                          const QVector<QVariant>& values,const Cancellation& cancel) {
    const auto result=db.executeDefinition("SELECT 1 FROM "+analyticalJdbcName(profile,table.node)+
        " WHERE "+phoenixKeyPredicate(table,values),{2,8192,1024},cancel);
    if (cancel->load() || result.cancelled) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated || !result.rows.isEmpty())
        fail("Phoenix 行键已存在，整批改动已取消。");
}

QStringList analyticalJdbcTableChanges(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after) {
    const auto kind=p.driver;
    if (after.node.kind!="table" || after.columns.isEmpty() || isSystemCatalogNode(kind,after.node))
        fail("请选择用户范围的表并填写字段。");
    if (kind==K::GBase8a) return gbaseTableChanges(p,before,after);
    if (kind==K::Phoenix) return phoenixTableChanges(p,before,after);
    const auto name=analyticalJdbcName(p,after.node);
    const auto alter="ALTER TABLE "+name+" ";
    QSet<QString> names,origins;
    QMap<int,QString> keys;
    for (const auto& column:after.columns) {
        const auto canonical=column.name.toCaseFolded();
        if (names.contains(canonical)) fail("字段名不能重复。");
        names.insert(canonical);
        if (column.primaryKey) {
            if (keys.contains(column.primaryKey)) fail("主键字段顺序重复。");
            keys.insert(column.primaryKey,quoteIdentifier(column.name,kind));
        }
        if (!column.originalName.isEmpty()) {
            if (origins.contains(column.originalName) || std::none_of(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& original){return original.name==column.originalName;})) fail("请重新读取表结构。");
            origins.insert(column.originalName);
        }
    }
    for (const auto& object:after.objects) {
        if ((kind==K::Exasol && object.kind!=TableObjectKind::ForeignKey) || object.kind==TableObjectKind::Trigger ||
            (object.kind==TableObjectKind::Index && kind!=K::Teradata))
            fail("请使用此引擎的原生投影或约束工具。");
        if (object.kind==TableObjectKind::ForeignKey && (object.onDelete!="NO ACTION" || object.onUpdate!="NO ACTION" ||
            object.deferrable || object.initiallyDeferred))
            fail("此引擎的外键设计不支持动作和延迟约束。");
    }
    QStringList out;
    if (!before.exists) {
        QStringList fields;
        for (const auto& column:after.columns) fields<<fieldDefinition(column,kind);
        if (!keys.isEmpty()) fields<<(after.primaryKeyName.isEmpty()?QString{}:"CONSTRAINT "+quoteIdentifier(after.primaryKeyName,kind)+" ")+
            "PRIMARY KEY ("+keys.values().join(", ")+")";
        fields+=tableConstraints(p,after);
        if (kind==K::Exasol) {
            const auto distribution=after.node.tableProperties.value("exasolDistribution").toStringList();
            const auto partition=after.node.tableProperties.value("exasolPartition").toStringList();
            if (!distribution.isEmpty()) fields<<"DISTRIBUTE BY "+formatIdentifierList(distribution,kind);
            if (!partition.isEmpty()) fields<<"PARTITION BY "+formatIdentifierList(partition,kind);
        }
        out<<QString(kind==K::Teradata?"CREATE MULTISET TABLE ":"CREATE TABLE ")+name+" (\n    "+fields.join(",\n    ")+"\n)";
        out+=tableObjectCreates(p,{},after);
    } else {
        if (name!=analyticalJdbcName(p,before.node)) fail("请在导航中重命名表。");
        const auto keyNames=[](const TableDefinition& table) {
            QStringList result;
            for (const auto index:primaryKeyColumns(table)) result<<table.columns[index].name;
            return result;
        };
        const auto previousKeys=keyNames(before), nextKeys=keyNames(after);
        if (previousKeys!=nextKeys) {
            if (!previousKeys.isEmpty()) {
                design::name(before.primaryKeyName);
                out<<alter+"DROP CONSTRAINT "+quoteIdentifier(before.primaryKeyName,kind);
            }
        }
        out+=tableObjectDrops(p,before,after);
        for (const auto& column:before.columns) {
            const auto next=std::find_if(after.columns.cbegin(),after.columns.cend(),
                [&](const auto& value){return value.originalName==column.name;});
            if (next!=after.columns.cend() && *next==column) continue;
            if (!column.protectedReason.isEmpty()) fail(column.protectedReason);
            const auto old=quoteIdentifier(column.name,kind);
            if (next==after.columns.cend()) {
                if (kind==K::Exasol && (before.node.tableProperties.value("exasolDistribution").toStringList().contains(column.name) ||
                    before.node.tableProperties.value("exasolPartition").toStringList().contains(column.name)))
                    fail("请通过原生 SQL 调整分布键或分区键后再删除字段。");
                out<<alter+(kind==K::Teradata?"DROP ":"DROP COLUMN ")+old;
                continue;
            }
            if (next->name!=column.name) out<<alter+(kind==K::Teradata?"RENAME ":"RENAME COLUMN ")+old+" TO "+quoteIdentifier(next->name,kind);
            if (kind==K::Teradata) {
                if (next->type!=column.type || next->nullable!=column.nullable || next->defaultExpression!=column.defaultExpression) {
                    if (next->defaultExpression.isEmpty() && !column.defaultExpression.isEmpty())
                        fail("Teradata 删除现有默认表达式需要使用原生 SQL。");
                    const auto definition=fieldDefinition(*next,kind);
                    out<<alter+"ADD "+definition+(next->nullable && !column.nullable?" NULL":"");
                }
                continue;
            }
            const auto prefix=alter+"ALTER COLUMN "+quoteIdentifier(next->name,kind);
            if (kind==K::Exasol && (next->type!=column.type || next->nullable!=column.nullable)) {
                const auto definition=fieldDefinition(*next,kind);
                out<<alter+"MODIFY COLUMN "+definition+(next->nullable?" NULL":"");
            } else if (next->type!=column.type) {
                fieldDefinition(*next,kind);
                out<<prefix+" SET DATA TYPE "+next->type.simplified();
            }
            if (kind!=K::Exasol && next->nullable!=column.nullable) out<<prefix+(next->nullable?" DROP NOT NULL":" SET NOT NULL");
            if (next->defaultExpression!=column.defaultExpression) {
                design::expression(next->defaultExpression,kind);
                out<<prefix+(next->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+next->defaultExpression);
            }
        }
        for (const auto& column:after.columns)
            if (column.originalName.isEmpty()) out<<alter+(kind==K::Teradata?"ADD ":"ADD COLUMN ")+fieldDefinition(column,kind);
        if (previousKeys!=nextKeys && !keys.isEmpty()) out<<alter+"ADD PRIMARY KEY ("+keys.values().join(", ")+")";
        out+=tableObjectCreates(p,before,after);
    }
    if (before.comment!=after.comment) out<<"COMMENT ON TABLE "+name+" IS "+design::lit(after.comment,kind);
    for (const auto& column:after.columns) {
        const auto original=std::find_if(before.columns.cbegin(),before.columns.cend(),
            [&](const auto& value){return value.name==column.originalName;});
        if (column.comment!=(original==before.columns.cend()?QString{}:original->comment))
            out<<"COMMENT ON COLUMN "+name+"."+quoteIdentifier(column.name,kind)+" IS "+design::lit(column.comment,kind);
    }
    return out;
}
}
