#include "navidog/access.hpp"
#include "navidog/sql.hpp"
#include "jdbc_catalog.hpp"

#include <QDateTime>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult catalog(Database& database, JdbcMetadata kind, const QString& name,
                    const Cancellation& cancel, int count=4096) {
    if (cancel->load()) fail("Access 目录操作已停止。");
    auto rows=database.jdbcMetadata(kind,{},name,{count,8*1024*1024,512*1024},cancel);
    if (rows.cancelled || cancel->load()) fail("Access 目录操作已停止。");
    if (!rows.error.isEmpty()) fail(rows.error);
    if (rows.truncated || rows.cellTruncated) fail("Access 目录结果超过读取上限。");
    return rows;
}

QVariant field(const QueryResult& result, const QVector<QVariant>& row, const QString& name) {
    const auto key=std::find_if(result.columns.cbegin(),result.columns.cend(),
        [&](const auto& column){return column.compare(name,Qt::CaseInsensitive)==0;});
    return key==result.columns.cend() ? QVariant{} : row.value(key-result.columns.cbegin());
}

CatalogNode child(const CatalogNode& parent,const QString& kind,const QString& name,bool expandable=false) {
    auto node=parent;
    node.kind=kind;
    node.name=name;
    node.database.clear();
    node.schema.clear();
    node.expandable=expandable;
    return node;
}

CatalogNode tableNode(const CatalogNode& scope,const QVector<QVariant>& row) {
    auto node=child(scope,"table",row.value(0).toString(),true);
    node.object=node.name;
    node.key=row.value(3).toString();
    node.tableProperties["accessLinked"]=row.value(2).toString()=="1";
    node.detail=node.tableProperties.value("accessLinked").toBool() ? "链接表" : "本地表";
    return node;
}

bool readableQuery(const QString& kind) {
    return QStringList{"SELECT","UNION","CROSS_TAB"}.contains(kind);
}

QString indexFields(const QStringList& fields) {
    QStringList parts;
    for (auto name : fields) {
        const bool descending=name.endsWith(" DESC");
        if (descending) name.chop(5);
        parts<<accessIdentifier(name)+(descending ? " DESC" : "");
    }
    return parts.join(", ");
}

QString identifiers(const QStringList& fields) {
    QStringList parts;
    for (const auto& name : fields) parts<<accessIdentifier(name);
    return parts.join(", ");
}

QString deleteRule(int mode) {
    switch (mode) {
    case 0: return "CASCADE";
    case 2: return "SET NULL";
    case 4: return "SET DEFAULT";
    default: return "NO ACTION";
    }
}

QString actionSql(const QString& operation,const QString& rule) {
    if (rule.isEmpty() || rule=="NO ACTION" || rule=="RESTRICT") return {};
    if (QStringList{"CASCADE","SET NULL","SET DEFAULT"}.contains(rule)) return " ON "+operation+" "+rule;
    fail("Access 外键动作无效。");
}

QString nativeType(const TableColumn& column) {
    auto type=column.type.trimmed().toUpper();
    if (column.autoIncrement) return "COUNTER";
    static const QMap<QString,QString> aliases{{"YESNO","YESNO"},{"BOOLEAN","YESNO"},{"BIT","YESNO"},{"TINYINT","BYTE"},
        {"SMALLINT","SHORT"},{"INTEGER","LONG"},{"INT","LONG"},{"BIGINT","BIGINT"},{"REAL","SINGLE"},{"FLOAT","DOUBLE"},
        {"VARCHAR","TEXT"},{"CHAR","TEXT"},{"LONGVARCHAR","MEMO"},{"CLOB","MEMO"},{"LONGVARBINARY","OLE"},{"BLOB","OLE"},
        {"VARBINARY","BINARY"},{"TIMESTAMP","DATETIME"},{"DATE","DATETIME"},{"NUMERIC","DECIMAL"},{"UUID","GUID"}};
    const auto name=type.section('(',0,0).trimmed();
    if (aliases.contains(name)) type=aliases[name]+type.mid(name.size());
    static const QRegularExpression shape(R"(\A(TEXT|BINARY|DECIMAL)\(\s*([0-9]{1,3})(?:\s*,\s*([0-9]{1,2}))?\s*\)\z)");
    const auto match=shape.match(type);
    if (match.hasMatch()) {
        const int width=match.captured(2).toInt();
        const int scale=match.captured(3).toInt();
        if (width>0 && ((match.captured(1)=="DECIMAL" && width<=28 && scale<=width) ||
            (match.captured(1)!="DECIMAL" && width<=255 && match.captured(3).isEmpty())))
            return match.captured(1)+"("+QString::number(width)+
                (match.captured(3).isEmpty() ? QString{} : ","+QString::number(scale))+")";
    }
    static const QSet<QString> types{"YESNO","BYTE","SHORT","LONG","BIGINT","SINGLE","DOUBLE","CURRENCY",
        "COUNTER","TEXT","MEMO","OLE","BINARY","GUID","DATETIME","DECIMAL","HYPERLINK"};
    if (!types.contains(type)) fail("字段使用 UCanAccess 建表不支持的数据类型："+column.name+" / "+type);
    return type;
}

QString columnDdl(const TableColumn& column) {
    auto declaration=accessIdentifier(column.name)+" "+nativeType(column);
    auto value=column.defaultExpression.trimmed();
    if (value.startsWith('=')) value=value.mid(1).trimmed();
    if (!value.isEmpty() && !column.autoIncrement) {
        const auto source=value.toStdString();
        const auto parsed=sql::lex(source,sql::Dialect::SQLServer);
        if (!parsed.diagnostics.empty() || std::any_of(parsed.tokens.cbegin(),parsed.tokens.cend(),[&](const auto& token) {
            return token.kind==sql::TokenKind::Comment ||
                (token.kind==sql::TokenKind::Symbol && QString::fromStdString(source.substr(token.begin,token.end-token.begin))==";");
        })) fail("Access 默认值必须为单个表达式。");
        static const QRegularExpression valid(R"(\A(?:[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?|'(?:[^']|'')*'|"(?:[^"]|"")*"|#[^#\r\n]+#|(?:NOW|DATE|TIME)\(\)|TRUE|FALSE|NULL)\z)",
            QRegularExpression::CaseInsensitiveOption);
        if (!valid.match(value).hasMatch()) fail("请选择 Access 常量或 Date、Time、Now 作为字段默认值。");
        declaration+=" DEFAULT "+value;
    }
    if (!column.nullable && !column.autoIncrement) declaration+=" NOT NULL";
    return declaration;
}

QString createIndex(const CatalogNode& table,const TableObject& object) {
    if (object.columns.isEmpty()) fail("Access 索引必须指定字段。");
    return QString(object.unique ? "CREATE UNIQUE INDEX " : "CREATE INDEX ")+
        accessIdentifier(object.name)+" ON "+accessTableName(table)+" ("+indexFields(object.columns)+")";
}

QString createForeignKey(const CatalogNode& table,const TableObject& object) {
    if (object.columns.isEmpty() || object.columns.size()!=object.referenceColumns.size() ||
        !object.referenceSchema.isEmpty() || !object.referenceDatabase.isEmpty())
        fail("Access 外键只能引用当前文件，引用字段数需要一致。");
    return "ALTER TABLE "+accessTableName(table)+" ADD CONSTRAINT "+accessIdentifier(object.name)+
        " FOREIGN KEY ("+identifiers(object.columns)+") REFERENCES "+accessIdentifier(object.referenceTable)+
        " ("+identifiers(object.referenceColumns)+")"+actionSql("UPDATE",object.onUpdate)+actionSql("DELETE",object.onDelete);
}

QStringList primary(const TableDefinition& table) {
    QMap<int,QString> columns;
    for (const auto& column : table.columns) {
        if (!column.primaryKey) continue;
        if (columns.contains(column.primaryKey) || column.primaryKey<0) fail("Access 主键字段顺序重复。");
        columns.insert(column.primaryKey,column.name);
    }
    return columns.values();
}

QString primaryName(const TableDefinition& table) {
    return table.primaryKeyName.isEmpty() ? "PrimaryKey" : table.primaryKeyName;
}

void addRelationships(Database& db,TableDefinition& table,const Cancellation& token) {
    const auto rows=catalog(db,JdbcMetadata::ImportedKeys,table.node.object,token);
    QMap<QString,TableObject> foreign;
    QMap<QString,QMap<int,QPair<QString,QString>>> fields;
    for (const auto& row : rows.rows) {
        const auto name=field(rows,row,"FK_NAME").toString();
        const auto local=field(rows,row,"FKTABLE_NAME").toString();
        if (local.compare(table.node.object,Qt::CaseInsensitive)!=0 || name.isEmpty()) continue;
        auto& key=foreign[name];
        key.kind=TableObjectKind::ForeignKey;
        key.name=key.originalName=name;
        key.referenceTable=field(rows,row,"PKTABLE_NAME").toString();
        const auto deletion=field(rows,row,"DELETE_RULE");
        const auto update=field(rows,row,"UPDATE_RULE");
        key.onDelete=deletion.isNull() ? QString("NO ACTION") : deleteRule(deletion.toInt());
        key.onUpdate=update.isNull() ? QString("NO ACTION") : deleteRule(update.toInt());
        const auto ordinal=field(rows,row,"KEY_SEQ").toInt();
        auto& columns=fields[name];
        if (ordinal<=0 || columns.contains(ordinal)) fail("Access 外键目录字段顺序无效。");
        columns.insert(ordinal,{field(rows,row,"FKCOLUMN_NAME").toString(),field(rows,row,"PKCOLUMN_NAME").toString()});
    }
    for (auto key : foreign) {
        for (const auto& pair : fields[key.name]) {
            key.columns<<pair.first;
            key.referenceColumns<<pair.second;
        }
        table.objects<<std::move(key);
    }
}

void addIndexes(Database& db,TableDefinition& table,const Cancellation& token) {
    const auto rows=catalog(db,JdbcMetadata::Indexes,table.node.object,token);
    QMap<QString,TableObject> indexes;
    QMap<QString,QMap<int,QString>> fields;
    for (const auto& row : rows.rows) {
        const auto name=field(rows,row,"INDEX_NAME").toString();
        const auto column=field(rows,row,"COLUMN_NAME").toString();
        if (field(rows,row,"TABLE_NAME").toString().compare(table.node.object,Qt::CaseInsensitive)!=0 ||
            name.isEmpty() || column.isEmpty() || name.compare(table.primaryKeyName,Qt::CaseInsensitive)==0) continue;
        const auto ordinal=field(rows,row,"ORDINAL_POSITION").toInt();
        if (ordinal<=0 || fields[name].contains(ordinal)) fail("Access 索引目录字段顺序无效。");
        auto& index=indexes[name];
        index.kind=TableObjectKind::Index;
        index.name=index.originalName=name;
        index.unique=!field(rows,row,"NON_UNIQUE").toBool();
        index.protectedReason="UCanAccess 支持新增索引，现有索引按文件目录显示。";
        const auto directional=field(rows,row,"ASC_OR_DESC").toString()=="D" ? " DESC" : "";
        fields[name].insert(ordinal,column+directional);
    }
    for (auto index : indexes) {
        index.columns=fields[index.name].values();
        table.objects<<std::move(index);
    }
}
}

bool accessSystemName(const QString& name) {
    return name.startsWith("MSys",Qt::CaseInsensitive) || name.startsWith("~");
}

QString accessIdentifier(const QString& name) {
    if (name.isEmpty() || name.size()>64 || name!=name.trimmed() ||
        name.contains(QRegularExpression(R"([\p{Cc}.!\[\]`])")))
        fail("Access 对象名无效，请使用 1 至 64 个字符。");
    return "["+name+"]";
}

QString accessTableName(const CatalogNode& node) {
    if (!node.schema.isEmpty()) fail("Access 文件内没有独立 Schema。");
    return accessIdentifier(node.object);
}

bool accessLocalTable(const CatalogNode& node) {
    return node.kind=="table" && !node.key.isEmpty() && node.tableProperties.contains("accessLinked") &&
        !node.tableProperties.value("accessLinked").toBool() && !accessSystemName(node.object);
}

bool accessReadOnlyStatement(const QString& statement) {
    const auto source=statement.toStdString();
    const auto parsed=sql::lex(source,sql::Dialect::SQLServer);
    if (!parsed.diagnostics.empty()) return false;
    bool first=true, terminated=false;
    for (const auto& token : parsed.tokens) {
        if (token.kind==sql::TokenKind::Comment) continue;
        if (terminated) return false;
        const auto text=QString::fromStdString(source.substr(token.begin,token.end-token.begin)).toUpper();
        if (first && (token.kind!=sql::TokenKind::Word || (text!="SELECT" && text!="TRANSFORM"))) return false;
        if (token.kind==sql::TokenKind::Word && text=="INTO") return false;
        if (token.kind==sql::TokenKind::Symbol && text==";") terminated=true;
        first=false;
    }
    return !first;
}

bool accessWritableColumn(const TableColumn& column) {
    if (column.generation=="CALCULATED") return false;
    const auto type=column.type.section('(',0,0).toUpper();
    return !type.contains("COMPLEX") && !type.contains("ATTACH") && type!="OTHER" && type!="EXT_DATE_TIME" &&
        type!="OBJECT" && type!="UNKNOWN";
}

QString accessSavedQuery(Database& db,const CatalogNode& node,const Cancellation& token) {
    const auto rows=catalog(db,JdbcMetadata::AccessQueries,node.object,token,2);
    if (rows.rows.size()!=1 || rows.rows.front().value(0).toString()!=node.object ||
        (!node.key.isEmpty() && rows.rows.front().value(2).toString()!=node.key))
        fail("Access 保存查询身份已变化，请刷新目录。");
    return rows.rows.front().value(3).toString();
}

TableDefinition readAccessTable(Database& db,const CatalogNode& requested,const Cancellation& cancel,bool details) {
    const bool view=requested.kind=="view";
    auto node=requested;
    node.schema.clear();
    if (!view) {
        const auto tables=catalog(db,JdbcMetadata::AccessTables,requested.object,cancel,2);
        if (tables.rows.size()!=1 || tables.rows.front().value(0).toString().compare(requested.object,Qt::CaseInsensitive)!=0 ||
            (!requested.key.isEmpty() && requested.key!=tables.rows.front().value(3).toString()))
            fail("Access 表文件或目录已变化，请刷新后重试。");
        node=tableNode(node,tables.rows.front());
    }
    auto table=readJdbcTable(db,node,cancel,!view);
    for (auto& column : table.columns)
        if (column.primaryKey) column.attributes="accessExistingPrimary";
    if (view) {
        if (details) table.rawSql=accessSavedQuery(db,requested,cancel);
        table.detailsLoaded=details;
        return table;
    }
    if (accessLocalTable(node)) {
        const auto properties=catalog(db,JdbcMetadata::AccessProperties,node.object,cancel,1024);
        if (properties.rows.isEmpty()) fail("Access 未返回本地表属性。");
        for (const auto& row : properties.rows) {
            const auto name=row.value(0).toString();
            const auto native=row.value(1).toString();
            const auto rule=row.value(4).toString();
            if (name.isEmpty()) table.comment=row.value(2).toString();
            else {
                auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& value){return value.name==name;});
                if (column==table.columns.end()) continue;
                if (QStringList{"COMPLEX_TYPE","EXT_DATE_TIME","GUID","OLE","MEMO"}.contains(native)) column->type=native;
                if (native=="BIG_INT") column->type="BIGINT";
                column->comment=row.value(2).toString();
                if (const auto defaultValue=row.value(3).toString();!defaultValue.isEmpty()) column->defaultExpression=defaultValue;
                if (column->protectedReason.contains("生成") && !column->autoIncrement) column->generation="CALCULATED";
            }
            if (details && !rule.isEmpty()) {
                TableObject check;
                check.kind=TableObjectKind::Check;
                check.name=check.originalName=name.isEmpty() ? "表验证规则" : name+" · 字段验证规则";
                check.expression=rule;
                check.comment=row.value(5).toString();
                check.protectedReason="Access 验证规则来自文件属性。";
                if (!name.isEmpty()) check.columns= QStringList{name};
                table.objects<<std::move(check);
            }
        }
        if (details) {
            addRelationships(db,table,cancel);
            addIndexes(db,table,cancel);
            try { table.rawSql=accessTableDdl(table).join(";\n")+";"; }
            catch (const std::exception&) { table.rawSql.clear(); }
        }
    }
    table.detailsLoaded=details;
    return table;
}

CatalogResult loadAccessCatalog(Database& db,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult result;
    try {
        if (parent.kind=="connection") {
            result.nodes={child(parent,"tables","表",true),child(parent,"views","保存查询",true)};
        } else if (parent.kind=="tables") {
            for (const auto& row : catalog(db,JdbcMetadata::AccessTables,{},cancel).rows) {
                const auto node=tableNode(parent,row);
                if (!node.name.isEmpty() && !accessSystemName(node.name)) result.nodes<<node;
            }
        } else if (parent.kind=="views") {
            for (const auto& row : catalog(db,JdbcMetadata::AccessQueries,{},cancel).rows) {
                const auto name=row.value(0).toString();
                const auto type=row.value(1).toString();
                if (name.isEmpty() || accessSystemName(name)) continue;
                auto node=child(parent,readableQuery(type) ? "view" : "accessSavedQuery",name);
                node.object=name;
                node.detail=type;
                node.key=row.value(2).toString();
                result.nodes<<std::move(node);
            }
        } else if (parent.kind=="table") {
            result.nodes={child(parent,"columns","字段",true),child(parent,"indexes","索引",true),
                child(parent,"primaryKeys","主键",true),child(parent,"foreignKeys","外键",true),child(parent,"checks","验证规则",true)};
        } else if (QStringList{"columns","indexes","primaryKeys","foreignKeys","checks"}.contains(parent.kind)) {
            auto relation=parent;
            relation.kind="table";
            const auto table=readAccessTable(db,relation,cancel,parent.kind!="columns");
            if (parent.kind=="columns") {
                for (const auto& column : table.columns) {
                    auto node=child(table.node,"column",column.name);
                    node.detail=column.type;
                    node.comment=column.comment;
                    node.key=column.name;
                    result.nodes<<std::move(node);
                }
            } else if (parent.kind=="primaryKeys") {
                const auto fields=primary(table);
                if (!fields.isEmpty()) {
                    auto node=child(table.node,"primaryKey",primaryName(table));
                    node.detail=fields.join(", ");
                    result.nodes<<std::move(node);
                }
            } else for (const auto& object : table.objects) {
                const auto kind=tableObjectKindKey(object.kind);
                if ((parent.kind=="indexes" && object.kind!=TableObjectKind::Index) ||
                    (parent.kind=="foreignKeys" && object.kind!=TableObjectKind::ForeignKey) ||
                    (parent.kind=="checks" && object.kind!=TableObjectKind::Check)) continue;
                auto node=child(table.node,kind,object.name);
                node.detail=object.expression.isEmpty() ? object.columns.join(", ") : object.expression;
                node.comment=object.comment;
                result.nodes<<std::move(node);
            }
        }
    } catch (const std::exception& error) {
        result.cancelled=cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(error.what());
    }
    return result;
}

QStringList accessTableDdl(const TableDefinition& table) {
    if (table.columns.isEmpty() || accessSystemName(table.node.object)) fail("请选择普通 Access 表和至少一个字段。");
    QSet<QString> names;
    QStringList declarations;
    for (const auto& column : table.columns) {
        if (names.contains(column.name.toCaseFolded())) fail("Access 字段名重复。");
        names.insert(column.name.toCaseFolded());
        if (!column.generation.isEmpty() || !column.generatedExpression.isEmpty())
            fail("UCanAccess 建表不能持久化计算字段。");
        declarations<<columnDdl(column);
    }
    if (const auto fields=primary(table);!fields.isEmpty())
        declarations<<"CONSTRAINT "+accessIdentifier(primaryName(table))+" PRIMARY KEY ("+identifiers(fields)+")";
    QStringList statements{"CREATE TABLE "+accessTableName(table.node)+" (\n  "+declarations.join(",\n  ")+"\n)"};
    for (const auto& object : table.objects) {
        if (object.kind==TableObjectKind::Index) statements<<createIndex(table.node,object);
        else if (object.kind==TableObjectKind::ForeignKey) statements<<createForeignKey(table.node,object);
        else if (object.originalName.isEmpty()) fail("UCanAccess 无法将新验证规则写入 Access 文件。");
    }
    return statements;
}

QStringList accessTableChanges(const TableDefinition& before,const TableDefinition& after) {
    if (!before.exists) return accessTableDdl(after);
    if (!accessLocalTable(before.node) || before.node.object!=after.node.object)
        fail("请在当前 Access 文件的本地表中修改结构。");
    const auto table=accessTableName(before.node);
    QStringList statements;
    QSet<QString> seen;
    for (const auto& column : after.columns) {
        if (column.originalName.isEmpty()) {
            statements<<"ALTER TABLE "+table+" ADD COLUMN "+columnDdl(column);
            continue;
        }
        const auto original=std::find_if(before.columns.cbegin(),before.columns.cend(),
            [&](const auto& old){return old.name==column.originalName;});
        auto comparable=column;
        if (original!=before.columns.cend() && primary(before).isEmpty() && comparable.primaryKey>0) {
            comparable.primaryKey=original->primaryKey;
            comparable.nullable=original->nullable;
        }
        if (original==before.columns.cend() || *original!=comparable)
            fail("UCanAccess 只支持增加字段，不能持久化修改已有字段。");
        seen.insert(column.originalName);
    }
    if (seen.size()!=before.columns.size()) fail("UCanAccess 不能持久化删除已有字段。");
    const auto beforeKey=primary(before), afterKey=primary(after);
    if (beforeKey!=afterKey) {
        if (!beforeKey.isEmpty()) fail("UCanAccess 无法删除或替换已有主键。");
        statements<<"ALTER TABLE "+table+" ADD CONSTRAINT "+accessIdentifier(primaryName(after))+
            " PRIMARY KEY ("+identifiers(afterKey)+")";
    }
    for (const auto& old : before.objects) {
        const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& candidate) {
            return candidate.kind==old.kind && candidate.originalName==old.name;
        });
        if (replacement!=after.objects.cend() && *replacement==old) continue;
        if (old.kind!=TableObjectKind::ForeignKey) fail("UCanAccess 无法修改或删除此索引或验证规则。");
        statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+accessIdentifier(old.name);
    }
    for (const auto& object : after.objects) {
        const auto old=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& item) {
            return item.kind==object.kind && item.name==object.originalName;
        });
        if (old!=before.objects.cend() && *old==object) continue;
        if (object.kind==TableObjectKind::Index) statements<<createIndex(before.node,object);
        else if (object.kind==TableObjectKind::ForeignKey) statements<<createForeignKey(before.node,object);
        else fail("UCanAccess 无法将验证规则变更写入文件。");
    }
    return statements;
}

MetadataSnapshot collectAccessMetadata(Database& db,const ConnectionProfile& p,const Cancellation& token,bool fields,bool definitions,bool indexes) {
    MetadataSnapshot result;
    result.driver=p.driver;
    result.database=p.database;
    result.profileId=p.id;
    result.identity=metadataIdentity(p);
    result.key=metadataKey(p,p.database,{});
    result.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    result.serverVersion=db.serverVersion();
    result.verified=result.tablesComplete=result.routinesComplete=result.commentsRead=result.commentsComplete=true;
    result.columnsComplete=fields;
    result.definitionsRead=result.definitionsComplete=definitions;
    result.caseSensitive=false;
    for (const auto& directory : {"tables","views"}) {
        CatalogNode root;
        root.kind=directory;
        const auto entries=loadAccessCatalog(db,root,token);
        if (!entries.error.isEmpty() || entries.cancelled) fail(entries.error.isEmpty() ? "Access 目录读取已停止。" : entries.error);
        for (const auto& node : entries.nodes) {
            MetadataObject object;
            object.kind=node.kind;
            object.name=node.object;
            object.key=node.kind+":"+node.object;
            object.type=node.detail;
            object.packageName=node.key;
            try {
                if (definitions && node.kind!="table") object.definition=accessSavedQuery(db,node,token);
                if ((fields && node.kind=="view") || ((fields || indexes) && node.kind=="table")) {
                    const auto table=readAccessTable(db,node,token,indexes && node.kind=="table");
                    object.comments=table.comment;
                    object.type=table.node.detail;
                    if (indexes) for (const auto& index : table.objects) {
                        if (index.kind!=TableObjectKind::Index) continue;
                        MetadataObject item;
                        item.kind="index";
                        item.name=index.name;
                        item.key="index:"+node.object+":"+index.name;
                        item.type=index.columns.join(", ");
                        item.packageName=node.object;
                        result.objects<<std::move(item);
                    }
                    if (fields) for (const auto& column : table.columns) {
                        MetadataColumn value;
                        value.name=column.name;
                        value.type=column.type;
                        value.comments=column.comment;
                        value.ordinal=int(object.columns.size());
                        object.columns<<std::move(value);
                    }
                }
            } catch(const std::exception&) {
                if (token->load()) throw;
                if (node.kind=="table") result.columnsComplete=result.commentsComplete=false;
                else if (definitions) result.definitionsComplete=false;
            }
            result.objects<<std::move(object);
        }
    }
    return result;
}

QString accessValueSql(const QVariant& value,const QString& type) {
    if (value.isNull()) return "NULL";
    const auto name=type.section('(',0,0).toUpper();
    if (value.userType()==QMetaType::QByteArray ||
        QStringList{"OLE","BLOB","BINARY","VARBINARY","LONGVARBINARY","COMPLEX_TYPE","OTHER"}.contains(name))
        fail("Access OLE 或复杂字段请导出为 CSV 或 JSON。");
    if (QStringList{"DATETIME","TIMESTAMP","DATE","TIME"}.contains(name)) {
        auto date=value.toDateTime();
        if (!date.isValid()) {
            auto text=value.toString();
            text.replace(' ','T');
            date=QDateTime::fromString(text,Qt::ISODate);
        }
        if (!date.isValid()) fail("Access 日期值无效。");
        return "#"+date.toString("MM/dd/yyyy hh:mm:ss")+"#";
    }
    if (QStringList{"BIT","BOOLEAN","YESNO"}.contains(name)) return value.toBool() ? "TRUE" : "FALSE";
    if (QStringList{"BYTE","SHORT","SMALLINT","INT","INTEGER","LONG","BIGINT","COUNTER","FLOAT","SINGLE","DOUBLE","REAL","DECIMAL","NUMERIC","CURRENCY","MONEY"}.contains(name)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?\z)");
        const auto text=value.toString();
        if (!number.match(text).hasMatch()) fail("Access 数字值无效。");
        return text;
    }
    auto text=value.toString();
    if (text.contains(QChar(0))) fail("Access 文本不能包含 NUL。");
    return "'"+text.replace("'","''")+"'";
}
}
