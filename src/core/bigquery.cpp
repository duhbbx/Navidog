#include "quesail/bigquery.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QSaveFile>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }
QString projectId(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto project=profile.database.section('.',0,0);
    if (!node.database.isEmpty() && node.database!=project)
        fail("请选择此连接项目中的 BigQuery 对象。");
    return project;
}
QString schemaId(const ConnectionProfile& profile,const CatalogNode& node) {
    return node.schema.isEmpty() ? profile.database.section('.',1,1) : node.schema;
}
QString exactType(const QString& input) {
    const auto type=input.simplified();
    static const QRegularExpression scalar(
        R"(^(?:BOOL|INT64|FLOAT64|DATE|DATETIME|TIME|TIMESTAMP|GEOGRAPHY|JSON|INTERVAL|(?:STRING|BYTES)(?:\([1-9][0-9]{0,8}\))?|(?:NUMERIC|BIGNUMERIC)(?:\([1-9][0-9]?(?:,\s*[0-9]{1,2})?\))?|RANGE<(?:DATE|DATETIME|TIMESTAMP)>)$)",
        QRegularExpression::CaseInsensitiveOption);
    if (scalar.match(type).hasMatch()) return type.toUpper();
    if (type.startsWith("ARRAY<",Qt::CaseInsensitive) && type.endsWith('>') &&
        !type.mid(6).startsWith("ARRAY<",Qt::CaseInsensitive))
        return "ARRAY<"+exactType(type.mid(6,type.size()-7))+">";
    fail("请选择有效的 BigQuery 标量或数组类型。嵌套 STRUCT 可以通过 GoogleSQL 定义。");
}
QString checkedDefault(const QString& expression) {
    if (expression.isEmpty() || expression.size()>4096 || expression.contains(QChar(0)))
        fail("BigQuery 默认值表达式无效。");
    const auto bytes=expression.toUtf8();
    const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::GoogleSql);
    if (!lexed.diagnostics.empty() || lexed.tokens.empty()) fail("BigQuery 默认值表达式不完整。");
    int depth=0;
    for (const auto& token : lexed.tokens) {
        const auto raw=bytes.mid(token.begin,token.end-token.begin);
        if (token.kind==sql::TokenKind::Comment || raw==";" || raw=="@" || raw=="?")
            fail("BigQuery 默认值必须是一条表达式。");
        if (raw=="(" || raw=="[") ++depth;
        if (raw==")" || raw=="]") --depth;
        if (depth<0 || (raw=="," && depth==0)) fail("BigQuery 默认值必须是一条表达式。");
    }
    if (depth!=0) fail("BigQuery 默认值表达式不完整。");
    return expression;
}
QString columnDeclaration(const TableColumn& column,bool creating) {
    if (!column.generatedExpression.isEmpty() || column.autoIncrement || !column.attributes.isEmpty() ||
        !column.protectedReason.isEmpty()) fail("请通过 GoogleSQL 定义特殊字段选项。");
    QString definition=bigQueryIdentifier(column.name)+" "+exactType(column.type);
    if (!column.nullable) {
        if (!creating) fail("BigQuery 只能向现有表添加可空或重复字段。");
        definition+=" NOT NULL";
    }
    if (!column.defaultExpression.isEmpty()) {
        if (!creating) fail("请先添加可空字段，再设置默认值。");
        definition+=" DEFAULT "+checkedDefault(column.defaultExpression);
    }
    QStringList options;
    if (!column.comment.isEmpty()) options<<"description="+bigQueryString(column.comment);
    if (!column.collation.isEmpty()) definition+=" COLLATE "+bigQueryString(column.collation);
    if (!options.isEmpty()) definition+=" OPTIONS("+options.join(", ")+")";
    return definition;
}
QStringList keys(const TableDefinition& table) {
    QVector<QPair<int,QString>> ordered;
    for (const auto& column : table.columns) if (column.primaryKey>0) ordered<<qMakePair(column.primaryKey,column.name);
    std::stable_sort(ordered.begin(),ordered.end(),[](const auto& left,const auto& right){return left.first<right.first;});
    QStringList result;
    for (const auto& key : ordered) result<<key.second;
    return result;
}
QString columnNames(const QStringList& names) {
    QStringList quoted;
    for (const auto& name : names) quoted<<bigQueryIdentifier(name);
    return quoted.join(", ");
}
QString foreignKey(const ConnectionProfile& profile,const CatalogNode& node,const TableObject& object) {
    if (object.kind!=TableObjectKind::ForeignKey || object.columns.isEmpty() ||
        object.columns.size()!=object.referenceColumns.size() || object.referenceTable.isEmpty() ||
        object.deferrable || object.initiallyDeferred || object.onDelete!="NO ACTION" || object.onUpdate!="NO ACTION")
        fail("BigQuery 外键需要成对字段，且仅支持 NOT ENFORCED。");
    auto target=node;
    target.schema=object.referenceSchema.isEmpty() ? schemaId(profile,node) : object.referenceSchema;
    target.object=object.referenceTable;
    if (!object.referenceDatabase.isEmpty()) target.database=object.referenceDatabase;
    return (object.name.isEmpty() ? QString{} : "CONSTRAINT "+bigQueryIdentifier(object.name)+" ")+
        "FOREIGN KEY ("+columnNames(object.columns)+") REFERENCES "+bigQueryRelationName(profile,target)+
        " ("+columnNames(object.referenceColumns)+") NOT ENFORCED";
}
QString indexKind(const TableObject& index) {
    if (index.method=="SEARCH") return "SEARCH";
    if (index.method=="VECTOR" || index.method=="VECTOR IVF" || index.method=="VECTOR TREE_AH") return "VECTOR";
    fail("请选择 BigQuery SEARCH 或 VECTOR 索引。");
}
QStringList indexColumns(const TableObject& index) {
    if (index.expression.trimmed().compare("ALL COLUMNS",Qt::CaseInsensitive)==0) return {};
    const auto columns=parseIdentifierList(index.expression,K::BigQuery);
    if (columns.isEmpty()) fail("请选择索引字段。");
    QSet<QString> seen;
    for (const auto& column : columns) {
        if (seen.contains(column.toCaseFolded())) fail("索引字段不能重复。");
        seen.insert(column.toCaseFolded());
    }
    return columns;
}
QString createIndex(const QString& table,const TableObject& index) {
    const auto kind=indexKind(index);
    if (!index.sql.isEmpty() || index.unique || index.constraint || !index.predicate.isEmpty())
        fail("请选择受支持的 BigQuery 索引字段和类型。");
    const auto columns=indexColumns(index);
    if (kind=="VECTOR" && columns.size()!=1) fail("BigQuery 向量索引需要一个 ARRAY<FLOAT64> 字段。");
    return "CREATE "+kind+" INDEX "+bigQueryIdentifier(index.name)+" ON "+table+" ("+
        (columns.isEmpty()?QString("ALL COLUMNS"):columnNames(columns))+")"+
        (kind=="VECTOR" ? QString(" OPTIONS(index_type=")+bigQueryString(index.method.endsWith("TREE_AH")?"TREE_AH":"IVF")+")" : QString{});
}
QString changeSearchIndex(const QString& table,const TableObject& old,const TableObject& index) {
    if (indexKind(old)!="SEARCH" || old.name!=index.name || old.method!=index.method || old.sql!=index.sql)
        fail("BigQuery 支持在线编辑搜索索引字段。更改索引名称或向量设置请通过 SQL 明确重建。");
    const auto from=indexColumns(old), to=indexColumns(index);
    if (from.isEmpty() || to.isEmpty())
        fail("更改 ALL COLUMNS 模式需要按 BigQuery 原生规则重建索引。");
    QStringList actions;
    for (const auto& column : to)
        if (!from.contains(column)) actions<<"ADD COLUMN "+bigQueryIdentifier(column);
    for (const auto& column : from)
        if (!to.contains(column)) actions<<"DROP COLUMN "+bigQueryIdentifier(column);
    if (actions.isEmpty()) return {};
    return "ALTER SEARCH INDEX "+bigQueryIdentifier(old.name)+" ON "+table+" "+actions.join(", ")+" REBUILD";
}
QString description(const QString& comment) {
    return "description="+(comment.isEmpty() ? QString("NULL") : bigQueryString(comment));
}
}

QString bigQueryIdentifier(QString value) {
    if (value.isEmpty() || value.size()>4096 || value.contains(QChar(0))) fail("BigQuery 标识符无效。");
    value.replace("\\","\\\\").replace("`","\\`").replace('\n',"\\n").replace('\r',"\\r").replace('\t',"\\t");
    return "`"+value+"`";
}
QString bigQueryString(QString value) {
    if (value.contains(QChar(0))) fail("BigQuery 文本含空字符。");
    value.replace("\\","\\\\").replace("'","\\'").replace('\n',"\\n").replace('\r',"\\r").replace('\t',"\\t");
    return "'"+value+"'";
}
QString bigQueryDatasetName(const QString& project,const QString& dataset) {
    static const QRegularExpression projectPattern("^[a-z][a-z0-9-]{0,62}$"), datasetPattern("^[A-Za-z0-9_]{1,1024}$");
    if (!projectPattern.match(project).hasMatch() || !datasetPattern.match(dataset).hasMatch())
        fail("请选择有效的 BigQuery 项目与数据集。");
    return bigQueryIdentifier(project+"."+dataset);
}
QString bigQueryRelationName(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto project=projectId(profile,node), dataset=schemaId(profile,node);
    bigQueryDatasetName(project,dataset);
    if (node.object.isEmpty() || node.object.contains('.') || node.object.contains('*'))
        fail("请选择单个 BigQuery 对象。");
    return bigQueryIdentifier(project+"."+dataset+"."+node.object);
}
QString bigQueryInfo(const ConnectionProfile& profile,const CatalogNode& node,const QString& view) {
    const auto project=projectId(profile,node), dataset=schemaId(profile,node);
    bigQueryDatasetName(project,dataset);
    return bigQueryIdentifier(project)+"."+bigQueryIdentifier(dataset)+".INFORMATION_SCHEMA."+view;
}
QString bigQueryFieldType(const QJsonObject& field) {
    auto type=field.value("type").toString().toUpper();
    if (type=="INTEGER") type="INT64";
    else if (type=="FLOAT") type="FLOAT64";
    else if (type=="BOOLEAN") type="BOOL";
    else if (type=="RECORD" || type=="STRUCT") {
        QStringList children;
        for (const auto& value : field.value("fields").toArray()) {
            const auto child=value.toObject();
            auto name=child.value("name").toString();
            if (!name.isEmpty()) children<<bigQueryIdentifier(name)+" "+bigQueryFieldType(child);
        }
        type="STRUCT<"+children.join(", ")+">";
    } else if (type=="RANGE") {
        type+="<"+field.value("rangeElementType").toObject().value("type").toString()+">";
    }
    if ((type=="STRING" || type=="BYTES") && !field.value("maxLength").toString().isEmpty())
        type+="("+field.value("maxLength").toString()+")";
    if ((type=="NUMERIC" || type=="BIGNUMERIC") && !field.value("precision").toString().isEmpty()) {
        const auto scale=field.value("scale").toString();
        type+="("+field.value("precision").toString()+(scale.isEmpty()?QString{}:", "+scale)+")";
    }
    return field.value("mode")=="REPEATED" ? "ARRAY<"+type+">" : type;
}
bool bigQueryReadOnlySql(const QString& statement) {
    const auto bytes=statement.toUtf8();
    const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::GoogleSql);
    if (!lexed.diagnostics.empty()) return false;
    for (const auto& token : lexed.tokens) {
        if (token.kind==sql::TokenKind::Comment) continue;
        const auto word=bytes.mid(token.begin,token.end-token.begin).toUpper();
        return word=="SELECT" || word=="WITH" || word=="(";
    }
    return false;
}
bool bigQueryTransactionScript(const QString& script) {
    const auto bytes=script.toUtf8();
    if (bytes.contains('\0')) return false;
    const auto source=bytes.toStdString();
    const auto lexed=sql::lex(source,sql::Dialect::GoogleSql);
    if (!lexed.diagnostics.empty()) return false;
    const auto command=[&](const sql::StatementSpan& span) {
        QStringList words;
        for (const auto& token : lexed.tokens) {
            if (token.begin<span.begin) continue;
            if (token.end>span.end) break;
            if (token.kind==sql::TokenKind::Comment) continue;
            auto word=bytes.mid(token.begin,token.end-token.begin);
            if (word!=";") words<<QString::fromLatin1(word.toUpper());
        }
        return words.join(' ');
    };
    const auto statements=sql::splitStatements(source,sql::Dialect::GoogleSql,{4*1024*1024,100000});
    if (statements.size()<2 || command(statements.front())!="BEGIN TRANSACTION") return false;
    const auto end=command(statements.back());
    return end=="COMMIT TRANSACTION" || end=="ROLLBACK TRANSACTION" || end=="COMMIT" || end=="ROLLBACK";
}
CatalogNode readBigQueryMetadata(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    auto request=node;
    request.kind=node.kind=="schema" ? "bigQueryDatasetDetails" : "bigQueryTableDetails";
    const auto result=db.nativeCatalog(request,cancel);
    if (!result.error.isEmpty()) fail(result.error);
    if (result.cancelled || cancel->load()) fail("BigQuery 目录读取已停止。");
    if (result.nodes.size()!=1 || result.truncated) fail("BigQuery 未返回完整对象元数据。");
    return result.nodes.front();
}
TableDefinition readBigQueryTable(Database& db,const ConnectionProfile& profile,const CatalogNode& requested,
                                  const Cancellation& cancel,bool details) {
    auto node=requested;
    node.schema=schemaId(profile,node);
    node.database=projectId(profile,node);
    bigQueryRelationName(profile,node);
    TableDefinition table;
    table.node=readBigQueryMetadata(db,node,cancel);
    if (table.node.kind!=node.kind) fail("BigQuery 对象类型已变化，请刷新目录。");
    const auto properties=QJsonObject::fromVariantMap(table.node.tableProperties);
    const auto constraints=properties.value("tableConstraints").toObject();
    QStringList primary;
    for (const auto& item : constraints.value("primaryKey").toObject().value("columns").toArray())
        primary<<item.toString();
    for (const auto& entry : properties.value("schema").toObject().value("fields").toArray()) {
        const auto field=entry.toObject();
        TableColumn column;
        column.name=column.originalName=field.value("name").toString();
        column.type=bigQueryFieldType(field);
        column.nullable=field.value("mode")!="REQUIRED";
        column.primaryKey=primary.indexOf(column.name)+1;
        column.comment=field.value("description").toString();
        column.defaultExpression=field.value("defaultValueExpression").toString();
        column.collation=field.value("collation").toString();
        if (column.name.isEmpty() || column.type.isEmpty()) fail("BigQuery 字段元数据不完整。");
        table.columns<<column;
    }
    if (table.columns.isEmpty()) fail("BigQuery 对象未返回可用字段。");
    for (const auto& entry : constraints.value("foreignKeys").toArray()) {
        const auto item=entry.toObject(), target=item.value("referencedTable").toObject();
        TableObject key;
        key.kind=TableObjectKind::ForeignKey;
        key.name=key.originalName=item.value("name").toString();
        key.referenceDatabase=target.value("projectId").toString();
        key.referenceSchema=target.value("datasetId").toString();
        key.referenceTable=target.value("tableId").toString();
        for (const auto& pair : item.value("columnReferences").toArray()) {
            key.columns<<pair.toObject().value("referencingColumn").toString();
            key.referenceColumns<<pair.toObject().value("referencedColumn").toString();
        }
        if (key.name.isEmpty() || key.columns.isEmpty() || key.referenceTable.isEmpty())
            fail("BigQuery 外键元数据不完整。");
        table.objects<<key;
    }
    if (details && table.node.kind=="table" && table.node.detail=="TABLE")
        table.objects<<readBigQueryIndexes(db,profile,table.node,cancel);
    table.comment=table.node.comment;
    table.exists=true;
    table.detailsLoaded=details;
    if (details) {
        db.setQuerySchema(node.schema,cancel);
        const auto result=db.executeBound("SELECT ddl FROM "+bigQueryInfo(profile,node,"TABLES")+
                                          " WHERE table_name = ?",{node.object},{2,2*1024*1024,1048576},cancel);
        if (!result.error.isEmpty()) fail(result.error);
        if (result.cancelled || cancel->load()) fail("BigQuery 定义读取已停止。");
        if (result.truncated || result.cellTruncated || result.rows.size()!=1)
            fail("BigQuery 未返回单一完整定义。");
        table.rawSql=result.rows.front().value(0).toString();
    }
    return table;
}

QStringList bigQueryTableChanges(const ConnectionProfile& profile,const TableDefinition& before,
                                 const TableDefinition& after) {
    if (after.node.kind!="table" || (!after.node.detail.isEmpty() && after.node.detail!="TABLE") ||
        (before.exists && before.node.detail!="TABLE"))
        fail("BigQuery 结构设计仅适用于本地表。");
    const auto table=bigQueryRelationName(profile,after.node);
    if (after.columns.isEmpty()) fail("至少保留一个 BigQuery 表字段。");
    QSet<QString> names;
    for (const auto& column : after.columns) {
        const auto name=column.name.toCaseFolded();
        if (name.isEmpty() || names.contains(name)) fail("BigQuery 表包含空字段名或重复字段名。");
        names.insert(name);
    }
    const auto primary=keys(after);
    QStringList statements;
    if (!before.exists) {
        QStringList declarations;
        for (const auto& column : after.columns) declarations<<columnDeclaration(column,true);
        if (!primary.isEmpty()) declarations<<"PRIMARY KEY ("+columnNames(primary)+") NOT ENFORCED";
        for (const auto& object : after.objects)
            if (object.kind!=TableObjectKind::Index) declarations<<foreignKey(profile,after.node,object);
        statements<<"CREATE TABLE "+table+" (\n    "+declarations.join(",\n    ")+"\n)"+
                     (after.comment.isEmpty()?QString{}:" OPTIONS("+description(after.comment)+")");
        for (const auto& object : after.objects)
            if (object.kind==TableObjectKind::Index) statements<<createIndex(table,object);
        return statements;
    }
    if (table!=bigQueryRelationName(profile,before.node)) fail("请在表菜单单独重命名 BigQuery 表。");
    const auto prefix="ALTER TABLE "+table+" ";
    for (const auto& old : before.objects)
        if (!after.objects.contains(old)) {
            if (old.kind==TableObjectKind::Index) {
                const auto changed=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& object) {
                    return object.kind==TableObjectKind::Index && object.originalName==old.name;
                });
                if (changed==after.objects.cend()) statements<<"DROP "+indexKind(old)+" INDEX "+bigQueryIdentifier(old.name)+" ON "+table;
                continue;
            }
            if (old.kind!=TableObjectKind::ForeignKey) fail("请选择支持的 BigQuery 表约束操作。");
            statements<<prefix+"DROP CONSTRAINT "+bigQueryIdentifier(old.name);
        }
    const bool primaryChanged=keys(before)!=primary;
    if (primaryChanged && !keys(before).isEmpty()) statements<<prefix+"DROP PRIMARY KEY";
    QSet<QString> retained;
    for (const auto& current : after.columns) {
        const auto previous=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const TableColumn& column) {
            return column.name==current.originalName;
        });
        if (current.originalName.isEmpty()) {
            statements<<prefix+"ADD COLUMN "+columnDeclaration(current,false);
            continue;
        }
        if (previous==before.columns.cend() || retained.contains(previous->name)) fail("请刷新 BigQuery 表定义。");
        retained.insert(previous->name);
        const auto field=bigQueryIdentifier(current.name);
        if (current.name!=previous->name) statements<<prefix+"RENAME COLUMN "+bigQueryIdentifier(previous->name)+" TO "+field;
        const auto alter=prefix+"ALTER COLUMN "+field+" ";
        if (current.type!=previous->type) statements<<alter+"SET DATA TYPE "+exactType(current.type);
        if (current.nullable!=previous->nullable) {
            if (!current.nullable) fail("BigQuery 现有字段不能通过 ALTER 改为必填。");
            statements<<alter+"DROP NOT NULL";
        }
        if (current.defaultExpression!=previous->defaultExpression) {
            statements<<alter+(current.defaultExpression.isEmpty() ? "DROP DEFAULT" :
                              "SET DEFAULT "+checkedDefault(current.defaultExpression));
        }
        if (current.comment!=previous->comment) statements<<alter+"SET OPTIONS("+description(current.comment)+")";
        if (current.collation!=previous->collation || current.attributes!=previous->attributes ||
            current.generatedExpression!=previous->generatedExpression || current.autoIncrement!=previous->autoIncrement)
            fail("BigQuery 无法通过此入口修改所选字段属性。");
    }
    for (const auto& old : before.columns)
        if (!retained.contains(old.name)) statements<<prefix+"DROP COLUMN "+bigQueryIdentifier(old.name);
    if (primaryChanged && !primary.isEmpty()) statements<<prefix+"ADD PRIMARY KEY ("+columnNames(primary)+") NOT ENFORCED";
    for (const auto& object : after.objects) {
        if (before.objects.contains(object)) continue;
        if (object.kind!=TableObjectKind::Index) {
            statements<<prefix+"ADD "+foreignKey(profile,after.node,object);
            continue;
        }
        if (object.originalName.isEmpty()) statements<<createIndex(table,object);
        else {
            const auto old=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& entry) {
                return entry.kind==TableObjectKind::Index && entry.name==object.originalName;
            });
            if (old==before.objects.cend()) fail("请刷新 BigQuery 索引目录。");
            const auto alter=changeSearchIndex(table,*old,object);
            if (!alter.isEmpty()) statements<<alter;
        }
    }
    if (before.comment!=after.comment) statements<<prefix+"SET OPTIONS("+description(after.comment)+")";
    return statements;
}
bool bigQueryScalarColumn(const TableColumn& column) {
    return QStringList{"BOOL","INT64","FLOAT64","NUMERIC","BIGNUMERIC","STRING","BYTES","DATE","TIME","DATETIME","TIMESTAMP"}
        .contains(column.type.section('(',0,0).trimmed().toUpper());
}
QString bigQueryDataValue(const TableColumn& column) {
    if (!bigQueryScalarColumn(column)) fail("此 BigQuery 字段不支持标量参数。");
    return "CAST(? AS "+column.type.section('(',0,0).trimmed().toUpper()+")";
}
QString bigQueryValueSql(const QVariant& value,const QString& type) {
    if (value.isNull()) return "NULL";
    TableColumn column;
    column.type=type;
    const auto base=type.section('(',0,0).trimmed().toUpper();
    if (base=="BYTES") {
        if (value.userType()!=QMetaType::QByteArray) fail("请重新读取完整 BigQuery BYTES 字段。");
        return "FROM_HEX('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    }
    if (base=="JSON") return "PARSE_JSON("+bigQueryString(value.toString())+")";
    if (base=="GEOGRAPHY") return "ST_GEOGFROMTEXT("+bigQueryString(value.toString())+")";
    if (base=="STRING") return bigQueryString(value.toString());
    if (!bigQueryScalarColumn(column)) fail("此 BigQuery 复合字段请导出为 CSV / JSON。");
    return "CAST("+bigQueryString(value.toString())+" AS "+base+")";
}

static QueryResult readInfo(Database& db,const QString& statement,const Cancellation& cancel,
                            const QVector<QVariant>& bindings={}) {
    const auto result=bindings.isEmpty() ? db.execute(statement,{10000,32*1024*1024,1048576},cancel) :
        db.executeBound(statement,bindings,{10000,32*1024*1024,1048576},cancel);
    if (!result.error.isEmpty()) fail(result.error);
    if (result.cancelled || cancel->load()) fail("BigQuery 目录读取已停止。");
    if (result.truncated || result.cellTruncated) fail("BigQuery 目录超过完整读取上限。");
    return result;
}
static QString infoIndexes(const ConnectionProfile& profile,const CatalogNode& node) {
    return "SELECT table_name,index_name,'SEARCH' AS kind,ddl,index_status FROM "+bigQueryInfo(profile,node,"SEARCH_INDEXES")+
           " UNION ALL SELECT table_name,index_name,'VECTOR',ddl,index_status FROM "+bigQueryInfo(profile,node,"VECTOR_INDEXES");
}
QVector<TableObject> readBigQueryIndexes(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                        const Cancellation& cancel) {
    db.setQuerySchema(node.schema,cancel);
    const auto indexes=readInfo(db,"SELECT index_name,kind,ddl FROM ("+infoIndexes(profile,node)+
                               ") WHERE table_name = ? ORDER BY kind,index_name",cancel,{node.object});
    if (indexes.rows.isEmpty()) return {};
    const auto columns=readInfo(db,
        "SELECT index_name,'SEARCH',index_column_name FROM "+bigQueryInfo(profile,node,"SEARCH_INDEX_COLUMNS")+
        " WHERE table_name = ? UNION DISTINCT SELECT index_name,'VECTOR',index_column_name FROM "+
        bigQueryInfo(profile,node,"VECTOR_INDEX_COLUMNS")+" WHERE table_name = ?",cancel,{node.object,node.object});
    QVector<TableObject> result;
    static const QRegularExpression allColumns(R"(\(\s*ALL\s+COLUMNS\s*\))",QRegularExpression::CaseInsensitiveOption);
    for (const auto& row : indexes.rows) {
        TableObject index;
        index.kind=TableObjectKind::Index;
        index.name=index.originalName=row.value(0).toString();
        index.method=row.value(1).toString();
        index.sql=row.value(2).toString();
        for (const auto& column : columns.rows)
            if (column.value(0)==index.name && column.value(1)==index.method) index.columns<<column.value(2).toString();
        index.columns.removeDuplicates();
        std::sort(index.columns.begin(),index.columns.end());
        index.expression=allColumns.match(index.sql).hasMatch() ? "ALL COLUMNS" : columnNames(index.columns);
        result<<index;
    }
    return result;
}
MetadataSnapshot collectBigQueryMetadata(Database& db,const ConnectionProfile& profile,const QString& dataset,
                                         const Cancellation& cancel,bool fields,bool code,bool indexes) {
    MetadataSnapshot output;
    output.driver=K::BigQuery;
    output.profileId=profile.id;
    output.identity=metadataIdentity(profile);
    output.database=profile.database.section('.',0,0);
    output.schema=dataset.isEmpty() ? profile.database.section('.',1,1) : dataset;
    output.key=metadataKey(profile,output.database,output.schema);
    output.serverVersion=db.serverVersion();
    if (output.schema.isEmpty()) return output;
    CatalogNode scope;
    scope.kind="schema";
    scope.database=output.database;
    scope.schema=scope.name=output.schema;
    db.setQuerySchema(scope.schema,cancel);
    const auto add=[&](const QString& kind,const QString& name,const QString& type={}) -> MetadataObject& {
        MetadataObject object;
        object.database=scope.database;
        object.schema=scope.schema;
        object.name=name;
        object.kind=kind;
        object.type=type;
        object.key=metadataObjectFingerprint(kind,scope.schema,name);
        output.objects<<object;
        return output.objects.back();
    };
    const auto datasetData=readBigQueryMetadata(db,scope,cancel);
    add("schema",scope.schema,datasetData.detail).comments=datasetData.comment;
    QHash<QString,qsizetype> relation;
    const auto info=[&](const QString& view){return bigQueryInfo(profile,scope,view);};
    const auto tables=readInfo(db,"SELECT t.table_name,t.table_type,JSON_VALUE(o.option_value) FROM "+
        info("TABLES")+" AS t LEFT JOIN "+info("TABLE_OPTIONS")+
        " AS o ON o.table_name=t.table_name AND o.option_name='description' ORDER BY 1",cancel);
    for (const auto& row : tables.rows) {
        const auto name=row.value(0).toString(), type=row.value(1).toString();
        const QString kind=type=="VIEW" ? "view" : type=="MATERIALIZED VIEW" ? "materializedView" : "table";
        relation.insert(name,output.objects.size());
        add(kind,name,type=="BASE TABLE" ? "TABLE" : type).comments=row.value(2).toString();
    }
    output.tablesComplete=true;
    if (fields && !relation.isEmpty()) {
        const auto columns=readInfo(db,"SELECT c.table_name,c.column_name,c.data_type,c.ordinal_position,p.description FROM "+
            info("COLUMNS")+" AS c LEFT JOIN "+info("COLUMN_FIELD_PATHS")+
            " AS p ON p.table_name=c.table_name AND p.column_name=c.column_name AND p.field_path=c.column_name"
            " WHERE c.is_hidden='NO' ORDER BY 1,4",cancel);
        for (const auto& row : columns.rows) {
            const auto id=relation.value(row.value(0).toString(),-1);
            if (id<0) continue;
            MetadataColumn column;
            column.name=row.value(1).toString();
            column.type=row.value(2).toString();
            column.ordinal=row.value(3).toInt();
            column.comments=row.value(4).toString();
            output.objects[id].columns<<column;
        }
    }
    output.columnsComplete=fields;
    const auto routines=readInfo(db,"SELECT r.routine_name,r.routine_type,JSON_VALUE(o.option_value)"+
        (code ? QString(",r.ddl") : QString{})+" FROM "+info("ROUTINES")+" AS r LEFT JOIN "+info("ROUTINE_OPTIONS")+
        " AS o ON o.specific_name=r.specific_name AND o.option_name='description' ORDER BY 1",cancel);
    for (const auto& row : routines.rows) {
        const auto type=row.value(1).toString();
        auto& routine=add(type=="PROCEDURE" ? "procedure" : "function",row.value(0).toString(),type);
        routine.comments=row.value(2).toString();
        if (code) routine.definition=row.value(3).toString();
    }
    output.routinesComplete=true;
    if (indexes) {
        const auto rows=readInfo(db,infoIndexes(profile,scope),cancel);
        for (const auto& row : rows.rows) {
            auto& index=add("index",row.value(1).toString(),row.value(2).toString());
            index.packageName=row.value(0).toString();
            index.key=metadataObjectFingerprint("index",scope.schema,index.packageName+"."+index.name);
        }
    }
    output.commentsRead=output.commentsComplete=true;
    output.definitionsRead=true; // Cache namespace coverage even if code wasn't requested; callers key it separately.
    output.definitionsComplete=code;
    output.verified=true;
    output.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return output;
}

struct DatasetDefinition {
    QString name, sql;
    bool routine=false;
};
static QVector<int> datasetDefinitionOrder(const QVector<DatasetDefinition>& definitions,const CatalogNode& dataset) {
    QHash<QString,int> tableNames, routineNames;
    for (int i=0;i<definitions.size();++i) {
        auto& names=definitions[i].routine ? routineNames : tableNames;
        names.insert(definitions[i].name.toCaseFolded(),i);
    }
    QVector<QSet<int>> depends(definitions.size());
    for (int i=0;i<definitions.size();++i) {
        const auto bytes=definitions[i].sql.toUtf8();
        const auto parsed=sql::lex(bytes.toStdString(),sql::Dialect::GoogleSql);
        if (!parsed.diagnostics.empty()) fail("BigQuery 对象定义含无法识别的依赖："+definitions[i].name);
        QVector<QByteArray> tokens;
        for (const auto& token : parsed.tokens)
            if (token.kind!=sql::TokenKind::Comment) tokens<<bytes.mid(token.begin,token.end-token.begin);
        for (int j=1;j<tokens.size();++j) {
            const auto previous=tokens[j-1].toUpper();
            const auto first=tokens[j];
            if (first.isEmpty() || first.startsWith("'") || first.startsWith('"') || first.startsWith('(')) continue;
            if (previous!="FROM" && previous!="JOIN" && previous!="REFERENCES" && previous!="CALL" &&
                (j+1>=tokens.size() || tokens[j+1]!="(")) continue;
            QStringList parts;
            int end=j;
            do {
                auto name=QString::fromUtf8(tokens[end]);
                if (name.startsWith('`') && name.endsWith('`')) name=name.mid(1,name.size()-2);
                parts<<name.split('.');
                if (end+2>=tokens.size() || tokens[end+1]!=".") break;
                end+=2;
            } while (end<tokens.size() && parts.size()<3);
            if (parts.isEmpty() || parts.size()>3 || parts.contains(QString{})) continue;
            if ((parts.size()>=2 && parts[parts.size()-2].compare(dataset.schema,Qt::CaseInsensitive)!=0) ||
                (parts.size()==3 && parts.front().compare(dataset.database,Qt::CaseInsensitive)!=0)) continue;
            const auto name=parts.last().toCaseFolded();
            if (previous=="FROM" || previous=="JOIN" || previous=="REFERENCES") {
                const auto dependency=tableNames.value(name,-1);
                if (dependency>=0 && dependency!=i) depends[i].insert(dependency);
            }
            if (previous=="CALL" || tokens.value(end+1)=="(") {
                const auto dependency=routineNames.value(name,-1);
                if (dependency>=0 && dependency!=i) depends[i].insert(dependency);
            }
            j=end;
        }
    }
    QVector<int> order, incoming(definitions.size());
    QVector<QVector<int>> dependents(definitions.size());
    for (int i=0;i<definitions.size();++i) {
        incoming[i]=depends[i].size();
        if (incoming[i]==0) order<<i;
        for (const auto item : depends[i]) dependents[item]<<i;
    }
    for (int i=0;i<order.size();++i)
        for (const auto dependent : dependents[order[i]])
            if (--incoming[dependent]==0) order<<dependent;
    if (order.size()!=definitions.size()) fail("BigQuery 结构含循环依赖，请单独导出并安排创建顺序。");
    return order;
}

QString exportBigQueryDataset(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                               const TaskContext& context) {
    try {
        if (node.kind!="schema" || path.isEmpty()) fail("请选择 BigQuery 数据集和目标 SQL 文件。");
        const auto qualified=bigQueryDatasetName(projectId(profile,node),node.schema);
        auto target=profile;
        target.readOnly=true;
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        db->setQuerySchema(node.schema,context.cancel);
        const auto dataset=readBigQueryMetadata(*db,node,context.cancel);
        static const QRegularExpression locationPattern("^[A-Za-z0-9-]{1,80}$");
        if (!locationPattern.match(dataset.detail).hasMatch()) fail("BigQuery 目录未返回有效的数据集位置。");
        const auto regional=bigQueryIdentifier(projectId(profile,node))+"."+bigQueryIdentifier("region-"+dataset.detail.toLower());
        const auto metadata=readInfo(*db,"SELECT ddl FROM "+regional+
            ".INFORMATION_SCHEMA.SCHEMATA WHERE schema_name = ?",context.cancel,{node.schema});
        if (metadata.rows.size()!=1) fail("BigQuery 未返回唯一的数据集定义。");
        const auto relation=readInfo(*db,"SELECT table_name,table_type,ddl FROM "+bigQueryInfo(profile,node,"TABLES")+
            " ORDER BY CASE WHEN table_type='VIEW' THEN 2 WHEN table_type='MATERIALIZED VIEW' THEN 3 ELSE 1 END,table_name",context.cancel);
        const auto routines=readInfo(*db,"SELECT routine_name,ddl FROM "+bigQueryInfo(profile,node,"ROUTINES")+" ORDER BY routine_name",context.cancel);
        const auto indexes=readInfo(*db,infoIndexes(profile,node),context.cancel);
        QVector<DatasetDefinition> definitions;
        for (const auto& row : relation.rows) definitions<<DatasetDefinition{row.value(0).toString(),row.value(2).toString(),false};
        for (const auto& row : routines.rows) definitions<<DatasetDefinition{row.value(0).toString(),row.value(1).toString(),true};
        auto scope=node;
        scope.database=projectId(profile,node);
        const auto order=datasetDefinitionOrder(definitions,scope);
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto write=[&](QString sql) {
            if (context.cancel->load()) fail("BigQuery 导出已停止。");
            sql=sql.trimmed();
            if (sql.isEmpty()) fail("BigQuery 未返回某个对象的可重建定义。");
            if (!sql.endsWith(';')) sql+=';';
            const auto data=(sql+"\n\n").toUtf8();
            if (output.write(data)!=data.size()) fail(output.errorString());
        };
        const auto heading=("-- BigQuery dataset "+qualified+"\n"
            "-- Restore cross-dataset resources and referenced tables/routines before their dependents.\n"
            "-- IAM bindings are administered separately.\n\n").toUtf8();
        if (output.write(heading)!=heading.size()) fail(output.errorString());
        write(metadata.rows.front().value(0).toString());
        for (const auto index : order) write(definitions[index].sql);
        for (const auto& row : indexes.rows) write(row.value(3).toString());
        if (context.cancel->load()) fail("BigQuery 导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

}
