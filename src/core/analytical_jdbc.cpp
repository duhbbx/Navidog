#include "navidog/analytical_jdbc.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/data_edit.hpp"

#include "jdbc_catalog.hpp"
#include "table_design_internal.hpp"
#include <QSaveFile>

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
    if (!column.defaultExpression.isEmpty()) {
        design::expression(column.defaultExpression,kind);
        definition+=" DEFAULT "+column.defaultExpression;
    }
    if (!column.nullable) definition+=" NOT NULL";
    return definition;
}
}

bool hasAnalyticalJdbcWorkbench(K kind) {
    return kind==K::Vertica || kind==K::Teradata || kind==K::Exasol;
}

bool analyticalJdbcDatabaseScope(K kind) {
    return kind==K::Teradata || kind==K::GBase8a;
}

QString analyticalJdbcName(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto scope=analyticalJdbcDatabaseScope(profile.driver) ? node.database : node.schema;
    design::name(scope);
    design::name(node.object);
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

QString analyticalJdbcSchemaSql(K kind,const QString& schema) {
    design::name(schema);
    if (kind==K::Exasol)
        return "SELECT schema_name,schema_owner,schema_comment FROM EXA_ALL_SCHEMAS WHERE schema_name="+design::lit(schema,kind);
    if (kind==K::Vertica)
        return "SELECT schema_name,schema_owner FROM v_catalog.schemata WHERE schema_name="+design::lit(schema,kind);
    return {};
}

QString analyticalJdbcDefinitionSql(const ConnectionProfile& p,const CatalogNode& node) {
    const auto kind=p.driver;
    if (node.kind=="schema") return analyticalJdbcSchemaSql(kind,node.schema);
    if (kind==K::Teradata && node.kind=="database")
        return "SELECT DatabaseName,OwnerName,PermSpace,SpoolSpace,TempSpace FROM DBC.DatabasesV WHERE DatabaseName="+design::lit(node.database,kind);
    if (node.kind!="table" && node.kind!="view") return {};
    const auto name=analyticalJdbcName(p,node);
    if (kind==K::Exasol && node.kind=="view")
        return "SELECT view_text,scope_schema FROM EXA_ALL_VIEWS WHERE view_schema="+design::lit(node.schema,kind)+
            " AND view_name="+design::lit(node.object,kind);
    if (kind==K::Teradata) return QString(node.kind=="view"?"SHOW VIEW ":"SHOW TABLE ")+name;
    if (kind==K::Vertica) {
        if (node.kind=="view")
            return "SELECT view_definition,inherit_privileges FROM v_catalog.views WHERE table_schema="+
                design::lit(node.schema,kind)+" AND table_name="+design::lit(node.object,kind)+" AND NOT is_local_temp_view";
        return "SELECT EXPORT_TABLES('', "+design::lit(name,kind)+")";
    }
    return {};
}

TableDefinition readAnalyticalJdbcTable(Database& db,const ConnectionProfile& p,const CatalogNode& node,
                                        const Cancellation& cancel,bool details) {
    if (node.kind!="table" && node.kind!="view") fail("请选择表或视图。");
    analyticalJdbcName(p,node);
    auto lookup=node;
    if (p.driver==K::Teradata) lookup.schema=node.database;
    auto table=readJdbcTable(db,lookup,cancel,node.kind=="table");
    table.node=node;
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

QStringList analyticalJdbcTableChanges(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after) {
    const auto kind=p.driver;
    if (after.node.kind!="table" || after.columns.isEmpty() || isSystemCatalogNode(kind,after.node))
        fail("请选择用户范围的表并填写字段。");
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
        if (kind==K::Teradata || (kind==K::Exasol && object.kind!=TableObjectKind::ForeignKey) || object.kind==TableObjectKind::Trigger || object.kind==TableObjectKind::Index)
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
                if (next->type!=column.type || next->nullable!=column.nullable || next->defaultExpression!=column.defaultExpression)
                    fail("Teradata 现有字段的类型和属性调整请使用符合转换规则的原生 SQL。");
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
