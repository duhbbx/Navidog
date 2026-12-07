#include "quesail/kwdb.hpp"
#include "quesail/database_sql.hpp"
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::KwDb;

QString identifier(const QString& name) {
    return quoteIdentifier(name, driver);
}

QString literal(QString value) {
    value.replace("'", "''");
    return "'" + value + "'";
}

QueryResult query(Database& db, const QString& sql, const Cancellation& cancel) {
    auto result = db.execute(sql, {10000, 32 * 1024 * 1024, 256 * 1024}, cancel);
    if (cancel->load() || result.cancelled) throw std::runtime_error("KWDB 请求已取消。");
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    if (result.truncated || result.cellTruncated) throw std::runtime_error("KWDB 目录结果被截断。");
    return result;
}

int field(const QueryResult& rows, const QString& name) {
    return rows.columns.indexOf(name);
}

CatalogNode entry(const CatalogNode& parent, const QString& kind, const QString& name, bool expandable = false) {
    auto node = parent;
    node.kind = kind;
    node.name = name;
    node.key.clear();
    node.comment.clear();
    node.detail.clear();
    node.expandable = expandable;
    return node;
}

QString readDatabaseMode(Database& db, const QString& name, const Cancellation& cancel) {
    const auto result = query(db, "SHOW DATABASES", cancel);
    const int engine = field(result, "engine_type");
    for (const auto& row : result.rows) {
        if (row.value(0).toString() != name) continue;
        const auto mode = row.value(engine).toString();
        if (mode == "RELATIONAL" || mode == "TIME SERIES") return mode;
        break;
    }
    throw std::runtime_error("无法核对 KWDB 数据库的关系或时序模式。");
}

QString internalTable(const CatalogNode& node, const QString& name) {
    return identifier(node.database) + ".kwdb_internal." + name;
}

bool tableKind(const QString& type) {
    return type == "BASE TABLE" || type == "TIME SERIES TABLE" ||
           type == "SPARSE TIME SERIES TABLE" || type == "TEMPLATE TABLE";
}
}

QString kwdbSchemaName(const CatalogNode& node) {
    QStringList parts;
    if (!node.database.isEmpty()) parts << identifier(node.database);
    parts << identifier(node.schema.isEmpty() ? QString("public") : node.schema);
    return parts.join('.');
}

QString kwdbQualifiedName(const CatalogNode& node) {
    return kwdbSchemaName(node) + "." + identifier(node.object);
}

bool kwdbTimeSeries(const CatalogNode& node) {
    return node.tableProperties.value("kwdbEngine") == "TIME SERIES";
}

QString kwdbDatabaseMode(Database& db, const QString& name, const Cancellation& cancel) {
    return readDatabaseMode(db,name,cancel);
}

QStringList kwdbTimeSeriesTableSql(const TableDefinition& before, const TableDefinition& after) {
    const auto reject = [](const QString& message) { throw std::runtime_error(message.toStdString()); };
    const auto declaration = [&](const TableColumn& column) {
        static const QRegularExpression typePattern(R"(\A[A-Za-z][A-Za-z0-9_]*(?: [A-Za-z][A-Za-z0-9_]*)*(?:\([0-9]+(?:,[ ]*[0-9]+)?\))?\z)");
        if (!typePattern.match(column.type).hasMatch() || column.type.contains(" PRIMARY",Qt::CaseInsensitive) ||
            !column.generatedExpression.isEmpty() || column.autoIncrement)
            reject("KWDB 时序列需要有效的原生数据类型。");
        return identifier(column.name) + " " + column.type;
    };
    const auto defaultValue = [&](const TableColumn& column) {
        static const QRegularExpression expressionPattern(R"(\A(?:NULL|TRUE|FALSE|now\(\)|[+-]?[0-9]+(?:\.[0-9]+)?(?:[Ee][+-]?[0-9]+)?|'(?:''|[^'\\])*')\z)",
            QRegularExpression::CaseInsensitiveOption);
        if (!column.defaultExpression.isEmpty() && !expressionPattern.match(column.defaultExpression).hasMatch())
            reject("时序字段默认值请填写常量或 now()。");
        return column.defaultExpression;
    };
    if (after.node.object.trimmed().isEmpty() || after.node.object.contains(QChar::Null) || !after.objects.isEmpty())
        reject("请填写时序表名。时序标签索引请通过对应的索引 SQL 管理。");
    QStringList data, tags, primary;
    QSet<QString> names;
    for (const auto& column : after.columns) {
        if (column.name.trimmed().isEmpty() || column.name.contains(QChar::Null) || names.contains(column.name))
            reject("时序表字段名称为空或重复。");
        names.insert(column.name);
        auto sql = declaration(column);
        const auto value = defaultValue(column);
        if (column.attributes=="TAG" || column.attributes=="PRIMARY TAG") {
            if (!value.isEmpty()) reject("KWDB 标签不接受字段默认值。");
            tags << sql + (column.attributes=="PRIMARY TAG" || !column.nullable ? " NOT NULL" : "");
            if (column.attributes=="PRIMARY TAG") primary << identifier(column.name);
        } else {
            if (!column.attributes.isEmpty()) reject("字段角色请选择普通字段、TAG 或 PRIMARY TAG。");
            data << sql + (column.nullable ? " NULL" : " NOT NULL") + (value.isEmpty() ? QString{} : " DEFAULT " + value);
        }
    }
    if (data.size()<2 || after.columns.isEmpty() || !after.columns.front().attributes.isEmpty() ||
        !after.columns.front().type.startsWith("TIMESTAMP",Qt::CaseInsensitive) || after.columns.front().nullable ||
        primary.isEmpty() || primary.size()>4)
        reject("时序表首列需要非空时间戳，至少两个数据字段和 1 至 4 个主标签。");
    if (!before.exists) return {"CREATE TABLE " + kwdbQualifiedName(after.node) + " (" + data.join(", ") +
        ") TAGS (" + tags.join(", ") + ") PRIMARY TAGS (" + primary.join(", ") + ")"};
    const auto previousName = kwdbQualifiedName(before.node);
    const auto alter = "ALTER TABLE " + previousName + " ";
    QStringList statements;
    for (const auto& old : before.columns) {
        const auto next = std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& item) {
            return item.originalName == old.name;
        });
        const bool tag = old.attributes=="TAG" || old.attributes=="PRIMARY TAG";
        const QString role = tag ? "TAG " : "COLUMN ";
        if (old.attributes=="PRIMARY TAG" || old.name==before.columns.front().name) {
            if (next==after.columns.cend() || next->name!=old.name || next->type!=old.type ||
                next->attributes!=old.attributes || next->nullable!=old.nullable ||
                next->defaultExpression!=old.defaultExpression)
                reject("时序表首个时间戳和主标签的已有定义需要保留。");
            continue;
        }
        if (next==after.columns.cend()) {
            statements << alter + "DROP " + role + identifier(old.name);
            continue;
        }
        if (old.attributes!=next->attributes || old.nullable!=next->nullable)
            reject("已有时序字段的角色和可空性需要保留。");
        const auto field = identifier(next->name);
        if (old.name!=next->name) statements << alter + "RENAME " + role + identifier(old.name) + " TO " + field;
        if (old.type!=next->type) statements << alter + "ALTER " + (tag ? "" : role) + field + " TYPE " + next->type;
        if (old.defaultExpression!=next->defaultExpression)
            statements << alter + "ALTER COLUMN " + field + (next->defaultExpression.isEmpty() ? " DROP DEFAULT" :
                " SET DEFAULT " + defaultValue(*next));
    }
    for (const auto& column : after.columns) {
        if (!column.originalName.isEmpty()) continue;
        if (!column.nullable || column.attributes=="PRIMARY TAG")
            reject("时序表只能添加可空的数据列或普通标签。");
        const auto value = defaultValue(column);
        statements << alter + (column.attributes=="TAG" ? "ADD TAG " : "ADD COLUMN ") + declaration(column) +
            (value.isEmpty() ? QString{} : " DEFAULT " + value);
    }
    if (before.node.object!=after.node.object) statements << alter + "RENAME TO " + identifier(after.node.object);
    if (statements.size()>1) reject("KWDB 时序 DDL 使用自动提交。请每次保存一项结构修改。");
    return statements;
}

DataCommitResult appendKwDbTimeSeries(Database& db,const ConnectionProfile& profile,const TableDefinition& before,
                                      const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult result;
    bool pending = false;
    try {
        if (profile.readOnly || profile.http.enabled || before.node.kind!="table" || changes.size()>1000)
            throw std::runtime_error("请选择可写的 KWDB 时序表，单次追加最多 1000 行。");
        const auto current=readKwDbTable(db,profile,before.node,cancel,false);
        auto required=current.node.tableProperties.value("kwdbPrimaryTags").toStringList();
        if (!kwdbTimeSeries(current.node) || current.node.key!=before.node.key || current.columns!=before.columns ||
            required.isEmpty() || current.columns.isEmpty() ||
            current.node.tableProperties.value("kwdbPrimaryTags")!=before.node.tableProperties.value("kwdbPrimaryTags"))
            throw std::runtime_error("KWDB 时序表或主标签已变化，请重新加载。");
        required << current.columns.front().name;
        QVector<QPair<QString,QVector<QVariant>>> commands;
        for (const auto& change : changes) {
            if (change.state!=DataRowState::Inserted || change.values.size()!=current.columns.size())
                throw std::runtime_error("KWDB 时序数据页与导入工具仅支持新增记录。");
            QStringList fields, markers;
            QVector<QVariant> values;
            for (int index=0; index<current.columns.size(); ++index) {
                const auto& column=current.columns.at(index);
                const auto& value=change.values.at(index);
                if (required.contains(column.name) && (!change.touched.contains(index) || value.isNull() || !value.isValid()))
                    throw std::runtime_error("请填写 KWDB 时序记录的时间戳和所有主标签。");
                if (!change.touched.contains(index)) continue;
                fields << identifier(column.name);
                markers << bindDataColumn(values,value,driver,column);
            }
            commands << qMakePair("INSERT INTO "+kwdbQualifiedName(current.node)+" ("+fields.join(", ")+
                ") VALUES ("+markers.join(", ")+")",values);
        }
        for (const auto& [sql,values] : commands) {
            if (cancel->load()) break;
            pending=true;
            const auto response=db.executeBound(sql,values,{1,8192,2048},cancel);
            if (!response.error.isEmpty() || response.cancelled || response.affectedRows!=1)
                throw std::runtime_error(response.error.isEmpty() ? "KWDB 未确认一条新记录。" : response.error.toStdString());
            ++result.inserted;
            pending=false;
        }
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.commitUnknown=pending && (!db.healthy() || cancel->load());
    }
    result.cancelled=cancel->load();
    return result;
}

QString kwdbCopyTableSql(const TableDefinition& definition,const CatalogNode& destination) {
    const auto source=definition.rawSql.toUtf8();
    const auto lexed=sql::lex(source.toStdString(),sql::Dialect::PostgreSQL);
    std::string error;
    if (source.isEmpty() || !lexed.diagnostics.empty() ||
        !sql::isSingleStatement(source.toStdString(),sql::Dialect::PostgreSQL,error))
        throw std::runtime_error("KWDB 表包含无法复制的附加定义。");
    QVector<sql::Token> tokens;
    for (const auto& token:lexed.tokens)
        if (token.kind!=sql::TokenKind::Comment) tokens << token;
    const auto value=[&](int index) {
        const auto token=tokens.value(index);
        return source.mid(token.begin,token.end-token.begin);
    };
    if (value(0).toUpper()!="CREATE")
        throw std::runtime_error("KWDB 只复制普通用户表或时序表。");
    const int start=value(1).toUpper()=="SPARSE" ? 3 : 2;
    if (value(start-1).toUpper()!="TABLE" || tokens.size()<=start+1)
        throw std::runtime_error("未找到 KWDB 建表语句的表名。");
    int last=start;
    while (value(last+1)==".") last+=2;
    if (last>=tokens.size() || value(last+1)!="(")
        throw std::runtime_error("无法安全改写 KWDB 表名。");
    auto rewritten=source;
    rewritten.replace(tokens.at(start).begin,tokens.at(last).end-tokens.at(start).begin,
                      kwdbQualifiedName(destination).toUtf8());
    return QString::fromUtf8(rewritten);
}

QString kwdbDefinitionSql(const CatalogNode& node) {
    const auto name = kwdbQualifiedName(node);
    if (node.kind == "database") return "SHOW CREATE DATABASE " + identifier(node.database);
    if (node.kind == "procedure") return "SHOW CREATE PROCEDURE " + name;
    if (node.kind == "function") {
        return "SELECT routine_name, dtd_identifier, routine_definition FROM information_schema.routines "
               "WHERE routine_type='FUNCTION' AND specific_schema IS NULL AND routine_name=" + literal(node.object);
    }
    if (node.kind == "trigger") {
        const auto table = node.tableProperties.value("triggerTable").toString();
        auto owner = node;
        owner.object = table;
        return table.isEmpty() ? QString{} : "SHOW CREATE TRIGGER " + identifier(node.object) + " ON " + kwdbQualifiedName(owner);
    }
    if (node.kind == "view" || node.kind == "materializedView") return "SHOW CREATE VIEW " + name;
    if (node.kind == "table") return "SHOW CREATE TABLE " + name;
    return {};
}

TableDefinition readKwDbTable(Database& db, const ConnectionProfile& profile, const CatalogNode& catalogNode,
                             const Cancellation& cancel, bool details) {
    TableDefinition result;
    result.node = catalogNode;
    if (result.node.database.isEmpty()) result.node.database = profile.database;
    if (result.node.schema.isEmpty()) result.node.schema = "public";
    const auto& node = result.node;
    const auto name = kwdbQualifiedName(node);
    result.engine = kwdbDatabaseMode(db, node.database, cancel);
    result.node.tableProperties["kwdbEngine"] = result.engine;

    const auto columns = query(db, "SHOW COLUMNS FROM " + name + " WITH COMMENT", cancel);
    const auto tag = field(columns, "is_tag");
    const auto hidden = field(columns, "is_hidden");
    if (hidden < 0 || (kwdbTimeSeries(node) && tag < 0))
        throw std::runtime_error("KWDB 未返回字段的可见性或标签信息。");
    for (const auto& row : columns.rows) {
        if (row.value(hidden).toBool()) continue;
        TableColumn column;
        column.originalName = column.name = row.value(0).toString();
        column.type = row.value(1).toString();
        column.nullable = row.value(field(columns, "is_nullable")).toBool();
        column.defaultExpression = row.value(field(columns, "column_default")).toString();
        column.comment = row.value(field(columns, "comment")).toString();
        column.generatedExpression = row.value(field(columns, "generation_expression")).toString();
        if (!column.generatedExpression.isEmpty()) column.generation = "STORED";
        if (tag >= 0 && row.value(tag).toBool()) column.attributes = "TAG";
        result.columns << column;
    }
    result.exists = !result.columns.isEmpty();
    const auto identity = query(db,"SELECT descriptor_id, create_statement, descriptor_type FROM " +
        internalTable(node,"create_statements") + " WHERE database_name=" + literal(node.database) +
        " AND schema_name=" + literal(node.schema) + " AND descriptor_name=" + literal(node.object) +
        " AND state='PUBLIC'",cancel);
    if (result.exists && identity.rows.size()!=1)
        throw std::runtime_error("无法唯一确认 KWDB 对象的目录标识。");
    if (node.kind=="table" && result.exists && identity.rows.front().value(2).toString()!="table")
        throw std::runtime_error("此 KWDB 对象不是基础表。");
    bool numericIdentity = false;
    const auto oid = identity.rows.value(0).value(0).toULongLong(&numericIdentity);
    if (result.exists && (!numericIdentity || oid==0))
        throw std::runtime_error("KWDB 未返回有效的目录标识。");
    if (numericIdentity) result.node.key = QString::number(oid);
    const bool relationalTable = result.exists && node.kind == "table" && !kwdbTimeSeries(node);
    if (relationalTable) {
        const auto constraints = query(db, "SHOW CONSTRAINTS FROM " + name, cancel);
        for (const auto& row : constraints.rows) {
            if (row.value(2).toString() == "PRIMARY KEY")
                result.primaryKeyName = row.value(1).toString();
        }
        if (!result.primaryKeyName.isEmpty()) {
            const auto indexes = query(db, "SHOW INDEXES FROM " + name, cancel);
            bool allVisible = true;
            for (const auto& row : indexes.rows) {
                if (row.value(1).toString() != result.primaryKeyName || row.value(6).toBool()) continue;
                const auto column = std::find_if(result.columns.begin(), result.columns.end(), [&](const auto& item) {
                    return item.name == row.value(4).toString();
                });
                if (column == result.columns.end()) allVisible = false;
                else column->primaryKey = row.value(3).toInt();
            }
            // Implicit rowid is deliberately excluded from displayed column metadata.
            if (!allVisible)
                for (auto& column : result.columns) column.primaryKey = 0;
        }
    }
    if (result.exists && node.kind == "table" && kwdbTimeSeries(node)) {
        const auto tags = query(db,"SELECT tag_name, is_primary FROM " +
            internalTable(node,"kwdb_attributes") + " WHERE table_id=" + result.node.key +
            " ORDER BY tag_idx",cancel);
        QStringList primaryTags;
        for (const auto& row : tags.rows) {
            if (!row.value(1).toBool()) continue;
            const auto name = row.value(0).toString();
            primaryTags << name;
            const auto column = std::find_if(result.columns.begin(), result.columns.end(),[&](const auto& item) {
                return item.name == name;
            });
            if (column!=result.columns.end()) column->attributes = "PRIMARY TAG";
        }
        result.node.tableProperties["kwdbPrimaryTags"] = primaryTags;
    }
    if (details) {
        result.rawSql = identity.rows.value(0).value(1).toString();
        result.detailsLoaded = result.exists && !result.rawSql.isEmpty();
        if (relationalTable) readKwDbRelationalDetails(db,result,cancel);
    }
    return result;
}

CatalogResult loadKwDbCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& parent,
                              const Cancellation& cancel) {
    CatalogResult result;
    try {
        if (parent.kind == "connection") {
            const auto rows = query(db, "SHOW DATABASES WITH COMMENT", cancel);
            for (const auto& row : rows.rows) {
                auto node = entry(parent, "database", row.value(0).toString(), true);
                node.database = node.name;
                node.schema.clear();
                node.object.clear();
                node.detail = row.value(field(rows, "engine_type")).toString();
                node.comment = row.value(field(rows, "comment")).toString();
                node.tableProperties["kwdbEngine"] = node.detail;
                result.nodes << node;
            }
            result.nodes << entry(parent,"functions","Lua 函数",true);
        } else if (parent.kind == "database") {
            const auto database = parent.database.isEmpty() ? profile.database : parent.database;
            const auto mode = parent.tableProperties.value("kwdbEngine").toString();
            const auto engine = mode.isEmpty() ? kwdbDatabaseMode(db,database,cancel) : mode;
            const auto rows = query(db, "SHOW SCHEMAS FROM " + identifier(database), cancel);
            for (const auto& row : rows.rows) {
                auto node = entry(parent, "schema", row.value(0).toString(), true);
                node.database = database;
                node.schema = node.name;
                node.object.clear();
                node.tableProperties["kwdbEngine"] = engine;
                result.nodes << node;
            }
        } else if (parent.kind == "schema") {
            result.nodes << entry(parent, "tables", "表", true) << entry(parent, "views", "视图", true);
            if (!kwdbTimeSeries(parent))
                result.nodes << entry(parent, "materializedViews", "物化视图", true) <<
                    entry(parent, "procedures", "存储过程", true) << entry(parent, "triggers", "触发器", true);
        } else if (parent.kind == "tables" || parent.kind == "views" || parent.kind == "materializedViews") {
            const auto rows = query(db, "SHOW TABLES FROM " + kwdbSchemaName(parent) + " WITH COMMENT", cancel);
            for (const auto& row : rows.rows) {
                const auto type = row.value(1).toString();
                const auto actual = tableKind(type) ? QString("table") : type == "VIEW" ? QString("view") :
                    type == "MATERIALIZED VIEW" ? QString("materializedView") : QString{};
                if (actual.isEmpty() || parent.kind != actual + "s") continue;
                auto node = entry(parent, actual, row.value(0).toString(), true);
                node.object = node.name;
                node.detail = type;
                if (type.contains("TIME SERIES") || type=="TEMPLATE TABLE") node.tableProperties["kwdbEngine"]="TIME SERIES";
                node.comment = row.value(field(rows, "comment")).toString();
                result.nodes << node;
            }
        } else if (parent.kind == "table" || parent.kind == "view" || parent.kind == "materializedView") {
            result.nodes << entry(parent, "columns", "字段", true);
            if (parent.kind == "table") {
                result.nodes << entry(parent, "indexes", "索引", true);
                if (!kwdbTimeSeries(parent))
                    result.nodes << entry(parent, "foreignKeys", "外键", true) << entry(parent, "checks", "检查约束", true) <<
                        entry(parent, "triggers", "触发器", true);
            }
        } else if (parent.kind == "columns") {
            auto table = parent;
            table.kind = "view"; // Only column metadata is needed here.
            const auto metadata = readKwDbTable(db, profile, table, cancel, false);
            for (const auto& column : metadata.columns) {
                auto node = entry(parent, "column", column.name);
                node.detail = column.type + (column.attributes == "TAG" ? " · TAG" : "");
                node.comment = column.comment;
                result.nodes << node;
            }
        } else if (parent.kind == "indexes") {
            const auto rows = query(db, "SHOW INDEXES FROM " + kwdbQualifiedName(parent), cancel);
            for (const auto& row : rows.rows) {
                const auto name = row.value(1).toString();
                const auto existing = std::find_if(result.nodes.begin(), result.nodes.end(), [&](const auto& node) { return node.name == name; });
                if (existing == result.nodes.end()) result.nodes << entry(parent, "index", name);
            }
        } else if (parent.kind == "foreignKeys" || parent.kind == "checks") {
            const auto rows = query(db, "SHOW CONSTRAINTS FROM " + kwdbQualifiedName(parent), cancel);
            for (const auto& row : rows.rows) {
                const bool foreignKeys = parent.kind == "foreignKeys";
                if (row.value(2).toString() != (foreignKeys ? "FOREIGN KEY" : "CHECK")) continue;
                auto node = entry(parent, foreignKeys ? "foreignKey" : "check", row.value(1).toString());
                node.detail = row.value(3).toString();
                result.nodes << node;
            }
        } else if (parent.kind == "functions" || parent.kind == "procedures" || parent.kind == "triggers") {
            const bool function = parent.kind == "functions";
            const bool procedure = parent.kind == "procedures";
            const auto sql = function ? QString("SELECT function_name, argument_types FROM kwdb_internal.kwdb_functions ORDER BY function_name") :
                procedure ? "SHOW PROCEDURES FROM " + kwdbSchemaName(parent) + " WITH COMMENT" :
                "SELECT trigger_name, table_name FROM " + internalTable(parent, "kwdb_triggers") +
                " WHERE schema_name=" + literal(parent.schema) +
                (parent.object.isEmpty() ? QString{} : " AND table_name=" + literal(parent.object)) + " ORDER BY trigger_name";
            const auto rows = query(db, sql, cancel);
            for (const auto& row : rows.rows) {
                auto node = entry(parent, function ? "function" : procedure ? "procedure" : "trigger", row.value(0).toString());
                node.object = node.name;
                if (function) node.detail = row.value(1).toString();
                if (procedure) node.comment = row.value(1).toString();
                if (!function && !procedure) node.tableProperties["triggerTable"] = row.value(1).toString();
                result.nodes << node;
            }
        }
    } catch (const std::exception& error) {
        result.nodes.clear();
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}
}

namespace quesail {
namespace {
QString sourceName(const CatalogNode& node) {
    return node.kind=="function" || node.kind=="trigger" ? identifier(node.object) : kwdbQualifiedName(node);
}

CatalogNode triggerOwner(const CatalogNode& node) {
    auto parent = node;
    parent.object = node.tableProperties.value("triggerTable").toString();
    if (parent.object.isEmpty()) throw std::runtime_error("请选择 KWDB 触发器所属的关系表。");
    return parent;
}

QString proceduralBody(const QString& body) {
    auto escaped=body;
    escaped.replace("\\","\\\\");
    return "E"+literal(escaped);
}

QString storedSourceType(const CatalogNode& node) {
    return node.kind=="materializedView" ? QString("MATERIALIZED VIEW") : node.kind.toUpper();
}

QStringList grantsFor(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto type=node.kind=="procedure" ? QString("PROCEDURE ") : QString("TABLE ");
    const auto access=query(db,"SHOW GRANTS ON "+type+sourceName(node),cancel);
    const auto grantee=field(access,"grantee");
    const auto privilege=field(access,"privilege_type");
    static const QRegularExpression allowed(R"(\A[A-Z]+(?: [A-Z]+)*\z)");
    if (grantee<0 || privilege<0)
        throw std::runtime_error("KWDB 未返回完整授权，不能安全替换对象。");
    QStringList grants;
    for (const auto& row:access.rows) {
        const auto account=row.value(grantee).toString();
        const auto permission=row.value(privilege).toString();
        if (account=="admin" || account=="root") continue;
        if (account.isEmpty() || !allowed.match(permission).hasMatch())
            throw std::runtime_error("KWDB 返回了未知的对象授权。");
        grants << permission+" TO "+(account=="public" ? QString("PUBLIC") : identifier(account));
    }
    return grants;
}

void grantFor(Database& db,const CatalogNode& node,QString grant,const Cancellation& cancel) {
    grant.insert(grant.indexOf(" TO ")," ON "+
        (node.kind=="procedure" ? QString("PROCEDURE ") : QString("TABLE "))+sourceName(node));
    query(db,"GRANT "+grant,cancel);
}

QString renameView(const CatalogNode& before,const CatalogNode& after) {
    return "ALTER MATERIALIZED VIEW "+kwdbQualifiedName(before)+" RENAME TO "+identifier(after.object);
}

SourceDesignResult replaceMaterializedView(Database& db,const ConnectionProfile& profile,const SourceDefinition& before,
                                           const CatalogNode& node,const QString& ddl,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    auto staged=node, backup=node;
    const auto suffix=QUuid::createUuid().toString(QUuid::Id128).left(14);
    staged.object=staged.name="quesail_mv_"+suffix;
    backup.object=backup.name="quesail_mv_old_"+suffix;
    bool created=false, swapping=false, committed=false, commitAttempted=false;
    QString stagedIdentity;
    try {
        const auto key=before.node.key;
        bool idIsNumber=false;
        key.toULongLong(&idIsNumber);
        if (!idIsNumber) throw std::runtime_error("未获得 KWDB 物化视图标识。");
        const auto dependents=query(db,"SELECT dependedonby_name FROM "+internalTable(node,"forward_dependencies")+
            " WHERE descriptor_id="+key+" LIMIT 1",cancel);
        if (!dependents.rows.isEmpty()) throw std::runtime_error("物化视图存在依赖对象，请先迁移依赖。");
        const auto pg=identifier(node.database)+".pg_catalog.";
        const auto indexes=query(db,"SELECT 1 FROM "+pg+"pg_index WHERE indrelid = "+key+"::OID AND NOT indisprimary LIMIT 1",cancel);
        if (!indexes.rows.isEmpty()) throw std::runtime_error("物化视图包含额外索引，请通过 SQL 迁移。");
        const auto comments=query(db,"SELECT 1 FROM "+pg+"pg_description WHERE objoid="+key+"::OID AND objsubid>0 LIMIT 1",cancel);
        if (!comments.rows.isEmpty()) throw std::runtime_error("物化视图包含字段注释，请通过 SQL 迁移。");
        const auto grants=grantsFor(db,node,cancel);
        query(db,kwdbRewriteSource(staged,ddl),cancel);
        created=true;
        const auto draft=readKwDbSource(db,profile,staged,cancel);
        stagedIdentity=draft.node.key;
        if (stagedIdentity.isEmpty()) throw std::runtime_error("未获得新 KWDB 物化视图标识。");
        const auto defaults=grantsFor(db,staged,cancel);
        for (const auto& grant:defaults)
            if (!grants.contains(grant)) throw std::runtime_error("新物化视图的默认授权宽于原对象。");
        for (const auto& grant:grants)
            if (!defaults.contains(grant)) grantFor(db,staged,grant,cancel);
        if (!before.creationContext.value("comment").toString().isEmpty())
            query(db,"COMMENT ON TABLE "+kwdbQualifiedName(staged)+" IS "+literal(before.creationContext.value("comment").toString()),cancel);
        query(db,"BEGIN ISOLATION LEVEL SERIALIZABLE",cancel);
        swapping=true;
        const auto live=readKwDbSource(db,profile,node,cancel);
        if (live.node.key!=key || live.sql!=before.sql || live.creationContext!=before.creationContext ||
            grantsFor(db,node,cancel)!=grants)
            throw std::runtime_error("KWDB 原物化视图已被其他会话修改。");
        query(db,renameView(node,backup),cancel);
        query(db,renameView(staged,node),cancel);
        commitAttempted=true;
        query(db,"COMMIT",cancel);
        committed=true;
        result.applied=true;
        result.definition.node=node;
        result.definition.sql=ddl;
        try {
            result.definition=readKwDbSource(db,profile,node,cancellation());
            if (result.definition.node.key!=stagedIdentity)
                throw std::runtime_error("无法核对新物化视图的标识。");
            const auto old=readKwDbSource(db,profile,backup,cancellation());
            if (old.node.key!=key) throw std::runtime_error("无法核对备份视图的标识。");
            query(db,kwdbSourceDrop(backup),cancellation());
        } catch (const std::exception& error) {
            result.warning="旧物化视图备份 "+backup.object+" 需要复查。"+QString::fromUtf8(error.what());
        }
    } catch (const std::exception& error) {
        if (swapping && !committed && (!commitAttempted || (db.healthy() && !cancel->load() &&
            db.transactionState()!=TransactionState::Idle)))
            try { query(db,"ROLLBACK",cancellation()); result.rolledBack=true; } catch (const std::exception&) {}
        if (created && !committed && (!swapping || result.rolledBack)) {
            try {
                const auto draft=readKwDbSource(db,profile,staged,cancellation());
                if (stagedIdentity.isEmpty() || draft.node.key!=stagedIdentity)
                    throw std::runtime_error("未能核对临时视图标识。");
                query(db,kwdbSourceDrop(staged),cancellation());
                created=false;
            } catch (const std::exception& cleanup) {
                result.warning="请复查临时物化视图 "+staged.object+"。"+QString::fromUtf8(cleanup.what());
            }
        }
        result.partial=created && (!result.rolledBack || !result.warning.isEmpty());
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
    }
    return result;
}

QString routineCondition(const CatalogNode& node) {
    return "specific_name="+literal(node.object)+" AND "+
        (node.kind=="function" ? QString("specific_schema IS NULL") : "specific_schema="+literal(node.schema))+
        " AND routine_type="+literal(node.kind.toUpper());
}

QStringList routineDeclarations(Database& db,const CatalogNode& node,const Cancellation& cancel,SourceDefinition& definition) {
    const auto parameters = query(db,"SELECT parameter_name,dtd_identifier,parameter_mode FROM "+
        identifier(node.database)+".information_schema.parameters WHERE "+routineCondition(node)+
        " AND ordinal_position>0 ORDER BY ordinal_position",cancel);
    QStringList result;
    for (const auto& row : parameters.rows) {
        auto parameter = entry(node,"parameter",row.value(0).toString());
        if (parameter.name.isEmpty()) parameter.name = "arg_" + QString::number(result.size()+1);
        const auto type = row.value(1).toString();
        if (type.isEmpty()) throw std::runtime_error("KWDB 参数类型不可见。");
        parameter.detail = type;
        definition.parameters << parameter;
        result << identifier(parameter.name) + " " + type;
    }
    return result;
}
}

QString kwdbSourceTemplate(const CatalogNode& node) {
    const auto name = sourceName(node);
    if (node.kind=="function")
        return "CREATE FUNCTION " + name + "(n INT) RETURNS INT LANGUAGE LUA BEGIN " +
            literal("function "+node.object+"(n) return n end") + " END;";
    if (node.kind=="procedure")
        return "CREATE PROCEDURE "+name+"(p_value INT) $$BEGIN SELECT p_value; END$$;";
    if (node.kind=="trigger")
        return "CREATE TRIGGER "+name+" BEFORE INSERT ON "+kwdbQualifiedName(triggerOwner(node))+
            " FOR EACH ROW $$BEGIN INSERT INTO audit_log VALUES (NEW.id); END$$;";
    return "CREATE "+storedSourceType(node)+" "+name+" AS\nSELECT 1 AS value;";
}

QString kwdbSourceDrop(const CatalogNode& node) {
    if (node.kind=="trigger")
        return "DROP TRIGGER "+identifier(node.object)+" ON "+kwdbQualifiedName(triggerOwner(node));
    return "DROP "+storedSourceType(node)+" "+sourceName(node);
}

QString kwdbSourceCall(const SourceDefinition& definition) {
    const auto& node = definition.node;
    if (!isRoutineObject(node.kind)) throw std::runtime_error("请选择 KWDB 函数或存储过程。");
    QStringList arguments;
    for (const auto& item : definition.parameters) arguments << "CAST(NULL AS "+item.detail+")";
    const auto call = sourceName(node)+"("+arguments.join(", ")+")";
    return node.kind=="function" ? "SELECT "+call+" AS result;" : "CALL "+call+";";
}

QString kwdbRewriteSource(const CatalogNode& node,const QString& source) {
    const auto bytes = source.toUtf8();
    auto parsed = sql::lex(bytes.toStdString(),sql::Dialect::PostgreSQL);
    std::string problem;
    if (!parsed.diagnostics.empty() || !sql::isSingleStatement(bytes.toStdString(),sql::Dialect::PostgreSQL,problem))
        throw std::runtime_error("请输入单条 KWDB CREATE 定义。复合过程和触发器请用美元分隔符包裹正文。");
    QVector<sql::Token> tokens;
    for (const auto& item : parsed.tokens)
        if (item.kind!=sql::TokenKind::Comment) tokens << item;
    const auto value = [&](int index) {
        const auto item = tokens.value(index);
        return bytes.mid(item.begin,item.end-item.begin);
    };
    const auto type = storedSourceType(node);
    const auto nameStart = node.kind=="materializedView" ? 3 : 2;
    if (tokens.size()<=nameStart || value(0).toUpper()!="CREATE" ||
        (nameStart==3 ? value(1).toUpper()+" "+value(2).toUpper() : value(1).toUpper())!=type.toUtf8())
        throw std::runtime_error("KWDB 定义的对象类型与当前编辑器不一致。");
    const auto identifierEnd = [&](int start) {
        auto last = start;
        for (; last<tokens.size(); last+=2) {
            if (tokens.at(last).kind!=sql::TokenKind::Identifier && tokens.at(last).kind!=sql::TokenKind::Word)
                throw std::runtime_error("KWDB 对象名无效。");
            if (value(last+1)!=".") return last;
        }
        throw std::runtime_error("KWDB 对象名不完整。");
    };
    const auto nameEnd = identifierEnd(nameStart);
    auto ddl = bytes;
    if (node.kind=="trigger") {
        const auto on = nameEnd+3;
        if (value(on).toUpper()!="ON" || value(on+1).isEmpty())
            throw std::runtime_error("KWDB 触发器需要指定 BEFORE / AFTER、事件及所属表。");
        const auto targetEnd = identifierEnd(on+1);
        ddl.replace(tokens.at(on+1).begin,tokens.at(targetEnd).end-tokens.at(on+1).begin,
                    kwdbQualifiedName(triggerOwner(node)).toUtf8());
    }
    ddl.replace(tokens.at(nameStart).begin,tokens.at(nameEnd).end-tokens.at(nameStart).begin,sourceName(node).toUtf8());
    return QString::fromUtf8(ddl);
}

SourceDefinition readKwDbSource(Database& db,const ConnectionProfile& profile,const CatalogNode& requested,
                               const Cancellation& cancel) {
    SourceDefinition result;
    result.node = requested;
    if (result.node.database.isEmpty()) result.node.database = profile.database;
    if (result.node.schema.isEmpty() && result.node.kind!="function") result.node.schema = "public";
    const auto& node = result.node;
    if (isRoutineObject(node.kind)) {
        const auto routines = query(db,"SELECT routine_definition,dtd_identifier,definer,routine_comment FROM "+
            identifier(node.database)+".information_schema.routines WHERE "+routineCondition(node),cancel);
        if (routines.rows.size()!=1) throw std::runtime_error("未找到唯一 KWDB 例程。");
        const auto& row = routines.rows.front();
        const auto args = routineDeclarations(db,node,cancel,result).join(", ");
        const auto body = row.value(0).toString();
        if (body.isEmpty()) throw std::runtime_error("当前 KWDB 版本或权限未提供例程正文。");
        result.creationContext["owner"] = row.value(2).toString();
        result.creationContext["comment"] = row.value(3).toString();
        result.sql = "CREATE "+storedSourceType(node)+" "+sourceName(node)+"("+args+") ";
        if (node.kind=="function") {
            const auto type = row.value(1).toString();
            if (type.isEmpty()) throw std::runtime_error("未找到 KWDB 函数返回类型。");
            result.sql += "RETURNS "+type+" LANGUAGE LUA BEGIN "+proceduralBody(body)+" END";
        } else result.sql += proceduralBody(body);
    } else if (node.kind=="trigger") {
        const auto owner = triggerOwner(node);
        const auto rows = query(db,"SHOW TRIGGERS FROM "+kwdbQualifiedName(owner),cancel);
        const auto match = std::find_if(rows.rows.begin(),rows.rows.end(),[&](const auto& row) {
            return row.value(0).toString()==node.object;
        });
        if (match==rows.rows.end()) throw std::runtime_error("未找到 KWDB 触发器。");
        const auto peers=std::count_if(rows.rows.cbegin(),rows.rows.cend(),[&](const auto& row) {
            return row.value(1)==match->value(1) && row.value(2)==match->value(2);
        });
        result.creationContext["peers"] = int(peers);
        result.creationContext["enabled"] = match->value(5).toBool();
        const auto bodies = query(db,"SELECT create_statement, trigger_id FROM "+internalTable(node,"kwdb_triggers")+
            " WHERE schema_name="+literal(node.schema)+" AND table_name="+literal(owner.object)+
            " AND trigger_name="+literal(node.object),cancel);
        if (bodies.rows.size()!=1 || bodies.rows.front().value(0).toString().isEmpty())
            throw std::runtime_error("未找到 KWDB 触发器正文。");
        result.node.key = bodies.rows.front().value(1).toString();
        result.sql = "CREATE TRIGGER "+sourceName(node)+" "+match->value(1).toString()+" "+
            match->value(2).toString()+" ON "+kwdbQualifiedName(owner)+" FOR EACH ROW "+
            proceduralBody(bodies.rows.front().value(0).toString());
    } else {
        const auto table = readKwDbTable(db,profile,node,cancel,true);
        result.node = table.node;
        result.sql = table.rawSql;
        const auto names=query(db,"SHOW TABLES FROM "+kwdbSchemaName(node)+" WITH COMMENT",cancel);
        for (const auto& row:names.rows)
            if (row.value(0).toString()==node.object) result.creationContext["comment"]=row.value(2).toString();
    }
    result.exists = !result.sql.isEmpty();
    if (!result.exists) throw std::runtime_error("未找到 KWDB 对象定义。");
    return result;
}

SourceDesignResult applyKwDbSource(const ConnectionProfile& profile,const SourceDefinition& before,
                                  const CatalogNode& requested,const QString& source,bool remove,
                                  const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition = before;
    std::unique_ptr<Database> db;
    bool transaction = false, submitted = false, commitAttempted = false, committed = false;
    bool droppedFunction=false;
    try {
        auto node = requested;
        auto target = profile;
        if (!node.database.isEmpty()) target.database = node.database;
        node.database = target.database;
        if (node.schema.isEmpty() && node.kind!="function") node.schema = "public";
        if (node.object.isEmpty() || profile.readOnly || profile.http.enabled || isSystemCatalogNode(driver,node) ||
            (remove && !before.exists))
            throw std::runtime_error("请选择可写的 KWDB 用户对象。");
        target.advanced.initialSql.clear();
        db = connectDatabase(target);
        const auto mode = kwdbDatabaseMode(*db,node.database,cancel);
        if (mode=="TIME SERIES" && node.kind!="view")
            throw std::runtime_error("时序数据库内只开放普通视图的源代码操作。");
        const auto statement = remove ? QString{} : kwdbRewriteSource(node,source);
        const bool replace = before.exists && !remove;
        if (replace && mode=="TIME SERIES")
            throw std::runtime_error("时序视图可重命名。查询定义请通过新建视图迁移。");
        if (before.exists && (node.object!=before.node.object || node.database!=before.node.database ||
            node.schema!=before.node.schema || node.kind!=before.node.kind ||
            node.tableProperties.value("triggerTable")!=before.node.tableProperties.value("triggerTable")))
            throw std::runtime_error("KWDB 修改对象与原始目录位置不同。");
        if (replace && node.kind!="function" && node.kind!="materializedView") {
            query(*db,"BEGIN ISOLATION LEVEL SERIALIZABLE",cancel);
            transaction = true;
        }
        if (before.exists) {
            const auto live = readKwDbSource(*db,target,node,cancel);
            if (before.sql!=live.sql || before.node.key!=live.node.key || before.creationContext!=live.creationContext)
                throw std::runtime_error("KWDB 对象已变化，请重新读取后再保存。");
            if (replace && node.kind=="trigger" && (!live.creationContext.value("enabled").toBool() ||
                live.creationContext.value("peers").toInt()!=1))
                throw std::runtime_error("替换触发器会改变原顺序或启用状态，请先处理关联触发器。");
        }
        if (replace && node.kind=="materializedView")
            return replaceMaterializedView(*db,target,before,node,statement,cancel);
        QStringList grants;
        if (replace && (node.kind=="procedure" || node.kind=="view")) {
            grants=grantsFor(*db,node,cancel);
        }
        if (replace && node.kind=="function") {
            const auto user=query(*db,"SELECT current_user",cancel);
            if (user.rows.value(0).value(0).toString()!=before.creationContext.value("owner").toString())
                throw std::runtime_error("只有 Lua 函数原创建者可通过重建修改函数。");
        }
        if (before.exists) {
            submitted = true;
            query(*db,kwdbSourceDrop(node),cancel);
            droppedFunction=replace && node.kind=="function";
        }
        if (!remove) {
            submitted = true;
            query(*db,statement,cancel);
            for (const auto& grant : grants) grantFor(*db,node,grant,cancel);
            if (replace && node.kind=="view" && !before.creationContext.value("comment").toString().isEmpty())
                query(*db,"COMMENT ON TABLE "+sourceName(node)+" IS "+literal(before.creationContext.value("comment").toString()),cancel);
            if (replace && node.kind=="procedure" && !before.creationContext.value("comment").toString().isEmpty())
                query(*db,"COMMENT ON PROCEDURE "+sourceName(node)+" IS "+literal(before.creationContext.value("comment").toString()),cancel);
        }
        if (transaction) {
            commitAttempted = true;
            query(*db,"COMMIT",cancel);
            committed = true;
        }
        result.applied = true;
        result.deleted = remove;
        if (!remove) {
            result.definition.node = node;
            result.definition.sql = statement;
            result.definition.exists = true;
            try { result.definition = readKwDbSource(*db,target,node,cancel); }
            catch (const std::exception& exception) { result.refreshError = QString::fromUtf8(exception.what()); }
        }
    } catch (const std::exception& error) {
        if (transaction && !committed && db && (!commitAttempted || (db->healthy() && !cancel->load() &&
            db->transactionState()!=TransactionState::Idle))) {
            try {
                query(*db,"ROLLBACK",cancellation());
                result.rolledBack = true;
            } catch (const std::exception&) {}
        }
        if (droppedFunction && db && db->healthy()) {
            try {
                query(*db,before.sql,cancellation());
                result.restored=true;
            } catch (const std::exception& restore) {
                result.warning="Lua 函数修改未确认，恢复原定义也失败。"+QString::fromUtf8(restore.what());
            }
        }
        result.error = QString::fromUtf8(error.what());
        result.cancelled = cancel->load();
        result.partial = submitted && !result.rolledBack && !result.restored;
    }
    return result;
}
}
