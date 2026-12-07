#include "quesail/tdengine.hpp"
#include "quesail/result_export.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include "table_design_internal.hpp"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QSaveFile>
#include <QVersionNumber>
#include <cmath>

namespace quesail {
namespace {
using design::fail;
constexpr auto driver = DatabaseKind::Tdengine;
constexpr auto dialect = sql::Dialect::Tdengine;

bool nullValue(const QVariant& value) {
    return !value.isValid() || value.isNull();
}

QString tdString(QString text) {
    if (text.contains(QChar(0))) fail("TDengine 文本不能包含空字符");
    text.replace("\\", "\\\\").replace("'", "\\'");
    return "'" + text + "'";
}

bool isVersionAtLeast(const QString& version, const QVersionNumber& minimum) {
    static const QRegularExpression release(R"(\b(3\.[0-9]+\.[0-9]+(?:\.[0-9]+)?)\b)");
    return QVersionNumber::fromString(release.match(version).captured(1)) >= minimum;
}

QueryResult tdRead(Database& db, const QString& statement, const Cancellation& cancel, int maxRows = 10000) {
    auto result = db.execute(statement, {maxRows, 16 * 1024 * 1024, 1024 * 1024, true}, cancel);
    if (result.cancelled || cancel->load()) fail("TDengine 操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

void complete(const QueryResult& result) {
    if (result.truncated || result.cellTruncated) fail("TDengine 元数据返回不完整");
}

int fieldIndex(const QueryResult& result, const QString& name, int fallback = -1) {
    for (int index = 0; index < result.columns.size(); ++index)
        if (result.columns[index].compare(name, Qt::CaseInsensitive) == 0) return index;
    return fallback;
}

CatalogNode child(const CatalogNode& parent, const QString& kind, const QString& name, bool expandable = true) {
    CatalogNode node;
    node.kind = kind;
    node.name = name;
    node.database = kind == "database" ? name : parent.database;
    node.object = parent.object;
    node.expandable = expandable;
    return node;
}

QString scopeFilter(const CatalogNode& node) {
    return " WHERE db_name = " + tdString(node.database);
}

QString tableKind(const CatalogNode& node) {
    return node.tableProperties.value("tdengineTableKind").toString();
}

bool physicalTable(const CatalogNode& node) {
    const auto kind = tableKind(node);
    return kind == "NORMAL_TABLE" || kind == "CHILD_TABLE";
}

QVector<TableObject> tagIndexes(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto rows=tdRead(db,"SELECT index_name, column_name, index_type FROM information_schema.ins_indexes" +
        scopeFilter(node) + " AND table_name = " + tdString(node.object),cancel);
    complete(rows);
    QVector<TableObject> objects;
    for (const auto& row:rows.rows) {
        TableObject index;
        index.name=index.originalName=row.value(0).toString();
        index.columns=QStringList{row.value(1).toString()};
        index.expression=formatIdentifierList(index.columns,driver);
        index.method=row.value(2).toString();
        if (!index.method.contains("TAG",Qt::CaseInsensitive)) index.protectedReason="服务器系统索引";
        if (!index.name.isEmpty()) objects<<std::move(index);
    }
    return objects;
}

QString columnType(QString type) {
    type = type.simplified().toUpper();
    if (type.startsWith('U') && !type.contains(' ')) {
        const auto base = type.mid(1);
        if (base == "TINYINT" || base == "SMALLINT" || base == "INT" || base == "BIGINT")
            return base + " UNSIGNED";
    }
    return type;
}

QString typeBase(const QString& type) {
    return columnType(type).section('(', 0, 0).trimmed();
}

QString readDefinition(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto result = tdRead(db, tdengineDefinitionSql(node), cancel, 2);
    complete(result);
    const auto sql = result.rows.value(0).value(1).toString();
    if (result.rows.size() != 1 || sql.isEmpty() || sql.toUtf8().size() >= 65535)
        fail("TDengine 未返回完整的对象定义");
    return sql.trimmed();
}

void recoverCompositeKey(TableDefinition& table, const QString& ddl) {
    const auto tokens = design::tokens(ddl, driver);
    int depth = 0;
    QString field;
    bool nextField = false;
    for (qsizetype index = 0; index < tokens.size(); ++index) {
        const auto& token = tokens[index];
        if (token.text == "(") {
            ++depth;
            if (depth == 1) nextField = true;
            continue;
        }
        if (token.text == ")" && --depth == 0) break;
        if (depth != 1) continue;
        if (token.text == ",") {
            nextField = true;
            continue;
        }
        if (nextField) {
            field = design::unquote(token.text);
            nextField = false;
        }
        if (index + 1 == tokens.size() ||
            (token.text.compare("COMPOSITE", Qt::CaseInsensitive) != 0 &&
             token.text.compare("PRIMARY", Qt::CaseInsensitive) != 0) ||
            tokens[index + 1].text.compare("KEY", Qt::CaseInsensitive) != 0) continue;
        for (auto& column : table.columns) {
            if (column.name == field && column.primaryKey != 1) {
                column.primaryKey = 2;
                column.nullable = false;
            }
        }
    }
}

QVector<TableColumn> describe(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto result = tdRead(db, "DESCRIBE " + tdengineName(node), cancel);
    complete(result);
    QVector<TableColumn> columns;
    for (const auto& row : result.rows) {
        TableColumn column;
        column.name = column.originalName = row.value(0).toString();
        column.type = columnType(row.value(1).toString());
        if (column.name.isEmpty() || column.type.isEmpty()) fail("TDengine 返回不完整的字段定义");
        const auto length = row.value(2).toInt();
        const auto note = row.value(3).toString().toUpper();
        if (length > 0 && QStringList{"VARCHAR", "BINARY", "NCHAR", "VARBINARY", "GEOMETRY"}.contains(column.type))
            column.type += "(" + QString::number(length) + ')';
        if (note.startsWith("TAG")) {
            column.attributes = "TAG";
            column.protectedReason = "标签是整张表的属性，请在结构设计中设置";
        }
        columns << std::move(column);
    }
    if (columns.isEmpty()) fail("TDengine 未返回字段");
    return columns;
}

bool supportedScalar(const TableColumn& field) {
    return !QStringList{"GEOMETRY", "BLOB", "MEDIUMBLOB", "JSON"}.contains(typeBase(field.type));
}

QString keyPredicate(const TableDefinition& table, const QVector<QVariant>& values) {
    QStringList terms;
    for (const auto index : primaryKeyColumns(table)) {
        if (nullValue(values.value(index))) fail("TDengine 主键字段不能为空");
        const auto& field = table.columns[index];
        terms << tdengineIdentifier(field.name) + " = " + tdengineLiteral(values[index], field.type);
    }
    if (terms.isEmpty()) fail("TDengine 未返回可核对的主键");
    return terms.join(" AND ");
}

QStringList dataFields(const TableDefinition& table) {
    QStringList fields;
    for (const auto& column : table.columns)
        if (!tdengineTag(column)) fields << tdengineIdentifier(column.name);
    return fields;
}

bool matchingOriginal(const TableDefinition& table, const QVector<QVariant>& original,
                      const QVector<QVariant>& current) {
    int field = 0;
    for (qsizetype index = 0; index < table.columns.size(); ++index) {
        if (tdengineTag(table.columns[index])) continue;
        const auto before = original.value(index);
        const auto after = current.value(field++);
        if (nullValue(before) != nullValue(after) || (!nullValue(before) && before != after)) return false;
    }
    return field == current.size();
}
}

bool tdengineNativeClient(const QString& libraryPath) {
    static const QRegularExpression native(R"(^(?:lib)?taos(?:[.0-9]+)?\.(?:dylib|dll|so)(?:\.[0-9]+)*$)",
                                           QRegularExpression::CaseInsensitiveOption);
    return native.match(QFileInfo(libraryPath).fileName()).hasMatch();
}
QString tdengineIdentifier(const QString& name) {
    design::name(name);
    if (name.contains(QChar(0)) || name.contains('`') || name.contains('\n') || name.contains('\r'))
        fail("TDengine 标识符含有无效字符");
    return quoteIdentifier(name, driver);
}

QString tdengineName(const CatalogNode& node) {
    if (node.kind == "function") return tdengineIdentifier(node.object);
    return tdengineIdentifier(node.database) + '.' + tdengineIdentifier(node.object);
}

QString tdengineLiteral(const QVariant& value, const QString& requested) {
    if (nullValue(value)) return "NULL";
    const auto type = typeBase(requested);
    const auto text = value.toString();
    const auto number = text.trimmed();
    if (type == "TIMESTAMP") {
        static const QRegularExpression iso(
            R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}[ T][0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?(?:Z|[+-][0-9]{2}:[0-9]{2})?$)");
        bool ticks = false;
        number.toLongLong(&ticks);
        if (ticks) return number;
        if (!iso.match(number).hasMatch()) fail("请输入 TDengine 时间戳或 ISO 8601 日期时间");
        return tdString(number);
    }
    if (type == "BOOL" || type == "BOOLEAN" || (type.isEmpty() && value.userType() == QMetaType::Bool)) {
        if (number == "1" || number.compare("true", Qt::CaseInsensitive) == 0) return "TRUE";
        if (number == "0" || number.compare("false", Qt::CaseInsensitive) == 0) return "FALSE";
        fail("请输入布尔值 true 或 false");
    }
    auto base = type;
    const bool isUnsigned = base.endsWith(" UNSIGNED");
    if (isUnsigned) base.chop(9);
    const QStringList integerTypes{"TINYINT", "SMALLINT", "INT", "BIGINT"};
    if (integerTypes.contains(base) ||
        (type.isEmpty() && (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong ||
                           value.userType() == QMetaType::Int || value.userType() == QMetaType::UInt))) {
        bool ok = false;
        if (isUnsigned || value.userType() == QMetaType::ULongLong)
            number.toULongLong(&ok);
        else number.toLongLong(&ok);
        if (!ok) fail("TDengine 整数字段值无效");
        return number;
    }
    if (type == "DECIMAL") {
        static const QRegularExpression exact(R"(^[+-]?(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)$)");
        if (!exact.match(number).hasMatch()) fail("TDengine DECIMAL 需要精确的十进制数字");
        return number;
    }
    if (type == "FLOAT" || type == "DOUBLE" || (type.isEmpty() && value.userType() == QMetaType::Double)) {
        bool valid = false;
        const auto converted = number.toDouble(&valid);
        if (!valid || !std::isfinite(converted)) fail("TDengine 浮点字段需要有限数字");
        return number;
    }
    if (type == "VARBINARY" || (type.isEmpty() && value.userType() == QMetaType::QByteArray)) {
        auto bytes = value.toByteArray();
        if (value.userType() != QMetaType::QByteArray) {
            if (bytes.startsWith("\\x")) bytes.remove(0, 2);
            static const QRegularExpression hex(R"(^(?:[0-9a-fA-F]{2})*$)");
            if (!hex.match(QString::fromLatin1(bytes)).hasMatch()) fail("请输入十六进制二进制值");
            bytes = QByteArray::fromHex(bytes);
        }
        return QStringLiteral("'\\x") + QString::fromLatin1(bytes.toHex()) + '\'';
    }
    if (type == "GEOMETRY" || type == "BLOB" || type == "MEDIUMBLOB")
        fail("此字段需要 TDengine 专用的空间或大对象写入方式");
    return tdString(text);
}

bool tdengineTag(const TableColumn& field) {
    return field.attributes == "TAG";
}

QString tdengineDefinitionSql(const CatalogNode& node) {
    if (node.kind == "database") return "SHOW CREATE DATABASE " + tdengineIdentifier(node.database);
    if (node.kind == "view") return "SHOW CREATE VIEW " + tdengineName(node);
    if (node.kind == "tdStream") return "SHOW CREATE STREAM " + tdengineName(node);
    if (node.kind == "tdRsma") return "SHOW CREATE RSMA " + tdengineName(node);
    if (node.kind == "function") return "SELECT name, output_type, code_len, bufsize, create_time "
        "FROM information_schema.ins_functions WHERE name = " + tdString(node.object);
    if (tableKind(node).startsWith("VIRTUAL")) return "SHOW CREATE VTABLE " + tdengineName(node);
    return (tableKind(node) == "SUPER_TABLE" ? "SHOW CREATE STABLE " : "SHOW CREATE TABLE ") + tdengineName(node);
}

CatalogResult loadTdengineCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& parent,
                                 const Cancellation& cancel) {
    CatalogResult output;
    try {
        if (cancel->load()) { output.cancelled = true; return output; }
        if (parent.kind == "database") {
            output.nodes << child(parent,"tdStables","超级表") << child(parent,"tdChildren","子表")
                         << child(parent,"tables","普通表");
            if (!isSystemCatalogNode(driver, parent))
                output.nodes << child(parent,"views","视图") << child(parent,"tdStreams","流")
                             << child(parent,"tdRsmas","物化聚合");
            return output;
        }
        if (parent.kind == "table" || parent.kind == "view") {
            auto columns = child(parent, "columns", "字段与标签");
            columns.tableProperties = parent.tableProperties;
            columns.tableProperties["tdengineRelationKind"] = parent.kind;
            columns.key = parent.key;
            output.nodes << columns;
            if (tableKind(parent)=="SUPER_TABLE") {
                auto indexes=child(parent,"indexes","标签索引");
                indexes.tableProperties=parent.tableProperties;
                output.nodes<<indexes;
            }
            return output;
        }
        if (parent.kind == "indexes") {
            if (tableKind(parent)=="SUPER_TABLE")
                for(const auto& index:tagIndexes(db,parent,cancel)) {
                    auto node=child(parent,"index",index.name,false);
                    node.detail=index.method;
                    node.key=index.name;
                    node.tableProperties=parent.tableProperties;
                    node.tableProperties["tdengineSystemIndex"]=!index.protectedReason.isEmpty();
                    output.nodes<<std::move(node);
                }
            return output;
        }
        if (parent.kind == "columns") {
            auto relation = parent;
            relation.kind = parent.tableProperties.value("tdengineRelationKind","table").toString();
            for (const auto& field : describe(db,relation,cancel)) {
                auto node = child(parent,"column",field.name,false);
                node.detail = field.type + (tdengineTag(field) ? " · 标签" : "");
                node.tableProperties = parent.tableProperties;
                output.nodes << node;
            }
            return output;
        }
        QString statement, kind;
        if (parent.kind == "connection") {
            statement = "SHOW DATABASES";
            kind = "database";
        } else if (parent.kind == "tdStables") {
            statement = "SELECT * FROM information_schema.ins_stables" +
                scopeFilter(parent) + " ORDER BY stable_name";
            kind = "table";
        } else if (parent.kind == "tdChildren" || parent.kind == "tables") {
            statement = "SELECT table_name, stable_name, uid, type, table_comment FROM information_schema.ins_tables" +
                scopeFilter(parent) + (parent.kind == "tdChildren" ? " AND type = 'CHILD_TABLE'" : " AND type <> 'CHILD_TABLE'") +
                " ORDER BY table_name";
            kind = "table";
        } else if (parent.kind == "views") {
            statement = "SHOW " + tdengineIdentifier(parent.database) + ".VIEWS";
            kind = "view";
        } else if (parent.kind == "tdStreams") {
            statement = "SHOW " + tdengineIdentifier(parent.database) + ".STREAMS";
            kind = "tdStream";
        } else if (parent.kind == "tdRsmas") {
            statement = "SHOW " + tdengineIdentifier(parent.database) + ".RSMAS";
            kind = "tdRsma";
        } else if (parent.kind == "functions") {
            statement = "SHOW FUNCTIONS";
            kind = "function";
        } else return output;
        const auto result = tdRead(db, statement, cancel);
        output.truncated = result.truncated || result.cellTruncated;
        for (const auto& row : result.rows) {
            const auto name = row.value(0).toString();
            if (name.isEmpty()) continue;
            auto node = child(parent,kind,name,kind == "table" || kind == "view" || kind == "database");
            if (kind != "database") node.object = name;
            if (kind == "table") {
                const bool super = parent.kind == "tdStables";
                const auto category = super ? QString(row.value(fieldIndex(result,"isvirtual")).toBool() ?
                    "VIRTUAL_SUPER_TABLE" : "SUPER_TABLE") : row.value(3).toString();
                node.tableProperties["tdengineTableKind"] = category;
                if (super) node.key=row.value(fieldIndex(result,"uid")).toString();
                else {
                    node.key = row.value(2).toString();
                    node.tableProperties["tdengineStable"] = row.value(1).toString();
                }
                node.detail = category == "CHILD_TABLE" ? row.value(1).toString() : category;
                node.comment = row.value(super ? fieldIndex(result,"table_comment") : 4).toString();
            } else if (kind == "tdStream") node.detail = row.value(fieldIndex(result,"status",1)).toString();
            else if (kind == "function") node.database.clear();
            output.nodes << std::move(node);
        }
        if (parent.kind == "connection") {
            output.nodes << child(parent,"functions","用户自定义函数");
            output.serverVersion = db.serverVersion();
            output.detectedVersion = detectVersion(profile.driver, output.serverVersion);
        }
    } catch (const std::exception& error) {
        output.cancelled = cancel->load();
        if (!output.cancelled) output.error = QString::fromUtf8(error.what());
    }
    return output;
}

TableDefinition readTdengineTable(Database& db, const CatalogNode& node, const Cancellation& cancel, bool details) {
    TableDefinition table;
    table.node = node;
    table.exists = true;
    table.columns = describe(db, node, cancel);
    if (node.kind == "table" && !isSystemCatalogNode(driver, node)) {
        const auto candidates = tdRead(db,
            "SELECT uid, type, stable_name, table_comment FROM information_schema.ins_tables" + scopeFilter(node) +
            " AND table_name = " + tdString(node.object), cancel, 2);
        complete(candidates);
        if (candidates.rows.size() == 1) {
            const auto& metadata = candidates.rows.front();
            table.node.key = metadata.value(0).toString();
            table.node.tableProperties["tdengineTableKind"] = metadata.value(1).toString();
            table.node.tableProperties["tdengineStable"] = metadata.value(2).toString();
            table.comment = metadata.value(3).toString();
        } else if (candidates.rows.isEmpty()) {
            const auto stables = tdRead(db,"SELECT * FROM information_schema.ins_stables" +
                scopeFilter(node) + " AND stable_name = " + tdString(node.object), cancel, 2);
            if (stables.rows.size() != 1 || stables.truncated) fail("TDengine 对象已变化，请刷新目录");
            const auto& metadata=stables.rows.front();
            table.node.tableProperties["tdengineTableKind"] = metadata.value(fieldIndex(stables,"isvirtual")).toBool()
                ? "VIRTUAL_SUPER_TABLE" : "SUPER_TABLE";
            table.node.key=metadata.value(fieldIndex(stables,"uid")).toString();
            table.comment=metadata.value(fieldIndex(stables,"table_comment")).toString();
        } else fail("TDengine 对象标识无法唯一确认");
        if (!node.key.isEmpty() && node.key!=table.node.key) fail("TDengine 对象标识已变化，请刷新目录");
        const auto type = tableKind(table.node);
        if (physicalTable(table.node) || type == "SUPER_TABLE") {
            if (typeBase(table.columns.front().type) != "TIMESTAMP")
                fail("TDengine 物理表缺少主时间戳字段");
            table.columns.front().primaryKey = 1;
            table.columns.front().nullable = false;
            auto owningTable = table.node;
            if (type == "CHILD_TABLE") {
                owningTable.object = table.node.tableProperties.value("tdengineStable").toString();
                owningTable.tableProperties["tdengineTableKind"] = "SUPER_TABLE";
            }
            const auto ddl = readDefinition(db, owningTable, cancel);
            recoverCompositeKey(table, ddl);
            if (details && type != "CHILD_TABLE") table.rawSql = ddl;
        }
        table.engine = type;
        table.node.tableProperties["tdengineGuardedUpdate"] = isVersionAtLeast(db.serverVersion(), {3,4,4,2});
    }
    if (details) {
        if (table.rawSql.isEmpty()) table.rawSql = readDefinition(db,table.node,cancel);
        if (table.engine=="SUPER_TABLE") table.objects=tagIndexes(db,table.node,cancel);
        table.detailsLoaded = true;
    }
    return table;
}

bool tdengineCanWrite(const ConnectionProfile& profile, const TableDefinition& table) {
    return profile.driver == driver && !profile.readOnly && !profile.http.enabled &&
        table.node.kind == "table" && physicalTable(table.node) && !table.node.key.isEmpty() &&
        !primaryKeyColumns(table).isEmpty() && !isSystemCatalogNode(driver, table.node);
}

bool tdengineCanDelete(const TableDefinition& table) {
    return physicalTable(table.node) && primaryKeyColumns(table).size() == 1;
}

DataCommitResult writeTdengineRows(Database& db, const ConnectionProfile& profile, const TableDefinition& before,
                                   const QVector<DataRowChange>& changes, const Cancellation& cancel) {
    DataCommitResult out;
    try {
        if (changes.isEmpty()) return out;
        if (!tdengineCanWrite(profile,before) || changes.size() > 1000) fail("请选择可编辑的 TDengine 物理表");
        auto table = readTdengineTable(db,before.node,cancel,false);
        if (table.columns!=before.columns) {
            auto writableColumns=table.columns;
            writableColumns.erase(std::remove_if(writableColumns.begin(),writableColumns.end(),tdengineTag),
                writableColumns.end());
            if (writableColumns==before.columns) table.columns=std::move(writableColumns);
        }
        if (!tdengineCanWrite(profile,table) || table.node.key != before.node.key ||
            table.columns != before.columns || tableKind(table.node) != tableKind(before.node))
            fail("TDengine 表或字段结构已变化，请重新加载");
        struct Write {
            QString key, statement;
            DataRowState state;
            QVector<QVariant> original;
        };
        QVector<Write> writes;
        QSet<QString> seen;
        const auto target = tdengineName(table.node);
        const auto fields = dataFields(table);
        const auto guarded = table.node.tableProperties.value("tdengineGuardedUpdate").toBool();
        for (const auto& change : changes) {
            if (change.state == DataRowState::Clean) continue;
            if (change.values.size() != table.columns.size() ||
                (change.state != DataRowState::Inserted && change.original.size() != table.columns.size()))
                fail("TDengine 字段已变化，请重新加载");
            const auto key = keyPredicate(table,change.state == DataRowState::Inserted ? change.values : change.original);
            if (seen.contains(key)) fail("同一主键存在多项修改");
            seen.insert(key);
            Write write{key, {}, change.state, change.original};
            if (change.state == DataRowState::Inserted) {
                QStringList values;
                for (int index = 0; index < table.columns.size(); ++index) {
                    const auto& column = table.columns[index];
                    if (!tdengineTag(column))
                        values << tdengineLiteral(change.values[index],column.type);
                }
                write.statement = "INSERT INTO " + target + " (" + fields.join(", ") + ") VALUES (" + values.join(", ") + ")";
            } else if (change.state == DataRowState::Deleted) {
                if (!tdengineCanDelete(table)) fail("含组合主键的 TDengine 表不支持按单条记录删除");
                write.statement = "DELETE FROM " + target + " WHERE " + key;
            } else {
                QStringList assignments, replacement;
                QStringList beforeTerms;
                for (int index = 0; index < table.columns.size(); ++index) {
                    const auto& column = table.columns[index];
                    if (tdengineTag(column)) {
                        if (change.touched.contains(index)) fail("请使用表结构操作调整 TDengine 标签");
                        continue;
                    }
                    const auto name = tdengineIdentifier(column.name);
                    if (column.primaryKey || !supportedScalar(column)) {
                        replacement<<name;
                        if (change.touched.contains(index))
                            fail("TDengine 时间戳、组合键、标签和专用类型不能直接修改");
                        continue;
                    }
                    const auto previous = change.original[index];
                    beforeTerms << (nullValue(previous) ? name + " IS NULL"
                        : name + " = " + tdengineLiteral(previous,column.type));
                    const auto changed=change.touched.contains(index);
                    const auto value=changed ? tdengineLiteral(change.values[index],column.type) : name;
                    replacement<<value;
                    if (changed) assignments << name + " = " + value;
                }
                if (assignments.isEmpty()) continue;
                const auto where=" WHERE "+key+(beforeTerms.isEmpty()?QString{}:" AND "+beforeTerms.join(" AND "));
                if (guarded) write.statement="UPDATE "+target+" SET "+assignments.join(", ")+where;
                else write.statement="INSERT INTO "+target+" ("+fields.join(", ")+") SELECT "+
                    replacement.join(", ")+" FROM "+target+where;
            }
            writes << std::move(write);
        }
        for (const auto& write : writes) {
            if (cancel->load()) fail("TDengine 操作已停止");
            const auto current = tdRead(db, "SELECT " + fields.join(", ") + " FROM " + target +
                                        " WHERE " + write.key + " LIMIT 2", cancel, 2);
            complete(current);
            if (write.state == DataRowState::Inserted ? !current.rows.isEmpty()
                : current.rows.size() != 1 || !matchingOriginal(table,write.original,current.rows.front()))
                fail("目标记录已存在或发生变化，请重新加载");
            QueryResult result;
            try { result = db.execute(write.statement, {1}, cancel); }
            catch (...) { out.commitUnknown = true; throw; }
            if (result.executionUnknown || result.cancelled || cancel->load()) {
                out.commitUnknown = true;
                fail("TDengine 写入结果待确认");
            }
            if (!result.error.isEmpty()) fail(result.error);
            if (result.affectedRows != 1) fail("TDengine 未确认唯一目标记录");
            if (write.state == DataRowState::Inserted) ++out.inserted;
            else if (write.state == DataRowState::Deleted) ++out.deleted;
            else ++out.updated;
        }
    } catch (const std::exception& error) {
        out.cancelled = cancel->load();
        out.error = QString::fromUtf8(error.what());
        if (out.inserted || out.updated || out.deleted) {
            out.commitUnknown = true;
            out.error += QString("。已确认新增 %1 行，修改 %2 行，删除 %3 行。服务器逐条提交。")
                         .arg(out.inserted).arg(out.updated).arg(out.deleted);
        }
    }
    return out;
}

namespace {
QString tdColumnType(const TableColumn& field) {
    const auto type=columnType(field.type);
    static const QRegularExpression valid(
        R"(^(?:BOOL(?:EAN)?|(?:TINYINT|SMALLINT|INT|BIGINT)(?: UNSIGNED)?|FLOAT|DOUBLE|TIMESTAMP|JSON|BLOB|MEDIUMBLOB|(?:VARCHAR|BINARY|NCHAR|VARBINARY|GEOMETRY)\([1-9][0-9]{0,4}\)|DECIMAL\([1-9][0-9]?(?:, ?[0-9]{1,2})?\))$)");
    if (!valid.match(type).hasMatch()) fail("请选择 TDengine 原生类型与长度");
    if (!field.defaultExpression.isEmpty() || field.autoIncrement || !field.generatedExpression.isEmpty() ||
        !field.collation.isEmpty() || !field.comment.isEmpty())
        fail("该 TDengine 字段不支持所选附加属性");
    return type;
}

bool allowsWidthChange(const QString& type) {
    return QStringList{"VARCHAR","BINARY","NCHAR","VARBINARY","GEOMETRY"}.contains(type);
}

QString fieldDefinition(const TableColumn& field, bool addKey = false) {
    auto sql = tdengineIdentifier(field.name) + ' ' + tdColumnType(field);
    if (addKey && field.primaryKey > 1) sql += " COMPOSITE KEY";
    return sql;
}

QString sourceType(const QString& kind) {
    if (kind=="view") return "VIEW";
    if (kind=="function") return "FUNCTION";
    if (kind=="tdRsma") return "RSMA";
    if (kind=="tdStream") return "STREAM";
    fail("当前对象类型没有对应的 TDengine SQL 定义");
}

QVector<design::Token> statementTokens(const QString& source) {
    const auto bytes=source.toUtf8();
    std::string error;
    if (!sql::isSingleStatement({bytes.constData(),static_cast<std::size_t>(bytes.size())},dialect,error))
        fail("请输入一条 TDengine 对象定义");
    auto tokens=design::tokens(source,driver);
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),tokens.end());
    return tokens;
}

bool wordAt(const QVector<design::Token>& tokens, qsizetype index, const QString& word) {
    return index>=0 && index<tokens.size() && tokens[index].kind==sql::TokenKind::Word &&
        tokens[index].text.compare(word, Qt::CaseInsensitive)==0;
}
}

QString tdengineCopyCreate(const TableDefinition& before,const CatalogNode& destination) {
    const auto tokens=statementTokens(before.rawSql);
    const auto type=tableKind(before.node)=="SUPER_TABLE"?QString("STABLE"):QString("TABLE");
    if (!wordAt(tokens,0,"CREATE") || (!wordAt(tokens,1,type) && !wordAt(tokens,1,"TABLE")))
        fail("TDengine 未返回可复制的物理表定义");
    qsizetype at=2;
    if (wordAt(tokens,at,"IF") && wordAt(tokens,at+1,"NOT") && wordAt(tokens,at+2,"EXISTS")) at+=3;
    const auto name=design::unquote(tokens.value(at++).text);
    auto object=name;
    if (tokens.value(at).text==".") {
        if (name.compare(before.node.database,Qt::CaseInsensitive)!=0)
            fail("TDengine 表定义的数据库与目录不一致");
        ++at;
        object=design::unquote(tokens.value(at++).text);
    }
    if (object.compare(before.node.object,Qt::CaseInsensitive)!=0 || at>=tokens.size() ||
        (tokens[at].text!="(" && !wordAt(tokens,at,"USING")))
        fail("TDengine 表定义的目标与目录不一致");
    return "CREATE "+type+" "+tdengineName(destination)+" "+
        QString::fromUtf8(before.rawSql.toUtf8().mid(tokens[at].begin));
}

QStringList tdengineTableChanges(const TableDefinition& before, const TableDefinition& after) {
    const auto name = tdengineName(after.node);
    const auto super = tableKind(after.node)=="SUPER_TABLE";
    if (after.columns.size()<2 || typeBase(after.columns.front().type)!="TIMESTAMP" ||
        tdengineTag(after.columns.front()))
        fail("TDengine 需要以主时间戳开头的两个数据字段");
    QSet<QString> names;
    QStringList fields, tags;
    for (qsizetype index=0; index<after.columns.size(); ++index) {
        const auto& field=after.columns[index];
        const auto folded=field.name.toCaseFolded();
        if (names.contains(folded)) fail("TDengine 字段名称重复");
        names.insert(folded);
        if (field.primaryKey>1 && (index!=1 || tdengineTag(field)))
            fail("TDengine 的组合键只能指定第二个数据字段");
        if (tdengineTag(field)) tags << fieldDefinition(field);
        else fields << fieldDefinition(field,true);
    }
    if (fields.size()<2 || (super && tags.isEmpty())) fail("超级表需要至少一个标签");
    QStringList createIndexes;
    if (!after.objects.isEmpty() && !super) fail("TDengine 标签索引需要超级表");
    for (const auto& index:after.objects) {
        if (index.kind!=TableObjectKind::Index || index.unique || !index.predicate.isEmpty())
            fail("TDengine 只接受单个标签的原生索引");
        if (!index.originalName.isEmpty()) {
            const auto original=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& prior) {
                return prior.name==index.originalName;
            });
            if (original==before.objects.cend() || *original!=index)
                fail("TDengine 标签索引创建后不可修改。请明确增删索引");
            continue;
        }
        const auto columns=index.columns.isEmpty()?parseIdentifierList(index.expression,driver):index.columns;
        if (columns.size()!=1 || std::none_of(after.columns.cbegin(),after.columns.cend(),[&](const auto& column) {
            return column.name==columns.front() && tdengineTag(column);
        })) fail("请选择一个超级表标签");
        createIndexes<<"CREATE INDEX "+tdengineIdentifier(index.name)+" ON "+name+" ("+
            tdengineIdentifier(columns.front())+")";
    }
    if (!before.exists) {
        if (!super && !tags.isEmpty()) fail("请在超级表目录创建带标签的表");
        QString sql="CREATE " + QString(super?"STABLE ":"TABLE ") + name + " (" + fields.join(", ") + ')';
        if (super) sql += " TAGS (" + tags.join(", ") + ')';
        if (!after.comment.isEmpty()) sql += " COMMENT " + tdString(after.comment);
        return QStringList{sql}+createIndexes;
    }
    if ((!super && tableKind(before.node)!="NORMAL_TABLE") || before.node.object!=after.node.object ||
        before.node.database!=after.node.database || tableKind(before.node)!=tableKind(after.node))
        fail("请选择普通表或超级表来编辑字段结构");
    QStringList statements;
    for (const auto& index:before.objects) {
        if (std::any_of(after.objects.cbegin(),after.objects.cend(),[&](const auto& current) {
            return current.originalName==index.name;
        })) continue;
        if (!index.protectedReason.isEmpty()) fail("不能通过此入口删除服务器索引");
        statements<<"DROP INDEX "+tdengineIdentifier(index.name);
    }
    const auto alter="ALTER " + QString(super?"STABLE ":"TABLE ") + name + ' ';
    const auto existing = [&](const QString& original) {
        return std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& field) {
            return field.originalName == original;
        });
    };
    for (const auto& old : before.columns) {
        const auto field=existing(old.name);
        const QString category=tdengineTag(old)?"TAG ":"COLUMN ";
        const auto quoted=tdengineIdentifier(old.name);
        if (field==after.columns.cend()) {
            if (old.primaryKey) fail("不能删除 TDengine 主键字段");
            statements<<alter+"DROP "+category+quoted;
            continue;
        }
        if (old.primaryKey!=field->primaryKey || tdengineTag(old)!=tdengineTag(*field) ||
            (old.primaryKey && (old.name!=field->name || field->type!=old.type)))
            fail("TDengine 主键和字段用途不能通过当前编辑修改");
        if ((field->type!=old.type) && (!allowsWidthChange(typeBase(old.type)) || typeBase(old.type)!=typeBase(field->type) ||
            field->type.section('(',1).section(')',0,0).toInt()<=old.type.section('(',1).section(')',0,0).toInt()))
            fail("TDengine 现有字段仅允许扩展原可变长度类型");
        if (field->name!=old.name) statements << alter+"RENAME "+category+quoted+" "+tdengineIdentifier(field->name);
        if (field->type!=old.type) statements << alter+"MODIFY "+category+fieldDefinition(*field);
    }
    for (const auto& field:after.columns) {
        if (!field.originalName.isEmpty()) continue;
        if (field.primaryKey) fail("不能给已存在的 TDengine 表添加主键");
        statements << alter+"ADD "+QString(tdengineTag(field)?"TAG ":"COLUMN ")+fieldDefinition(field);
    }
    if (after.comment!=before.comment) statements<<alter+"COMMENT "+tdString(after.comment);
    return statements+createIndexes;
}

QString tdengineSourceTemplate(const CatalogNode& node) {
    const auto name = tdengineName(node);
    if (node.kind == "view")
        return "CREATE VIEW " + name + " AS\nSELECT * FROM " + tdengineIdentifier(node.database) + ".source_table;";
    if (node.kind == "function")
        return "CREATE FUNCTION " + name + " AS '/absolute/path/to/udf.so' OUTPUTTYPE DOUBLE;";
    if (node.kind == "tdRsma")
        return "CREATE RSMA " + tdengineIdentifier(node.object) + " ON " + tdengineIdentifier(node.database) +
            ".source_supertable FUNCTION(AVG(reading)) INTERVAL(5m);";
    return {};
}

QString tdengineSourceStatement(const CatalogNode& node, const QString& input, bool existing, bool rewriteTarget) {
    const auto tokens=statementTokens(input);
    const auto kind=sourceType(node.kind);
    const bool alter=wordAt(tokens,0,"ALTER");
    if (rewriteTarget) existing=alter || (wordAt(tokens,1,"OR") && wordAt(tokens,2,"REPLACE"));
    if (!wordAt(tokens,0,"CREATE") && !(alter && existing && node.kind=="tdRsma"))
        fail("TDengine 此处只接受对应对象的创建或修改语句");
    qsizetype index=1;
    const bool replace=wordAt(tokens,index,"OR") && wordAt(tokens,index+1,"REPLACE");
    if (replace) index+=2;
    if (node.kind=="function" && wordAt(tokens,index,"AGGREGATE")) ++index;
    if (!wordAt(tokens,index++,kind)) fail("TDengine 脚本对象类型与当前编辑器不一致");
    if (replace && (!existing || alter || (kind!="VIEW" && kind!="FUNCTION")))
        fail("此操作不能替换其他已存在的 TDengine 对象");
    if (existing && node.kind=="tdRsma" && !alter)
        fail("请用 ALTER RSMA 修改可调整的聚合函数");
    if (index>=tokens.size()) fail("缺少 TDengine 对象名");
    const auto first=tokens[index++];
    auto object=design::unquote(first.text);
    if (tokens.value(index).text==".") {
        if (node.kind=="function" || object.compare(node.database,Qt::CaseInsensitive)!=0)
            fail("目标数据库与编辑器不一致");
        ++index;
        object=design::unquote(tokens.value(index++).text);
    }
    if ((!rewriteTarget && object.compare(node.object,Qt::CaseInsensitive)!=0) || index>=tokens.size() ||
        (node.kind=="view" && !wordAt(tokens,index,"AS")) ||
        (node.kind=="function" && !wordAt(tokens,index,"AS")) ||
        (node.kind=="tdRsma" && !wordAt(tokens,index,alter?"FUNCTION":"ON")))
        fail("请确认 TDengine 脚本目标及语句主体");
    const auto scope=tdengineName(node);
    const auto body=QString::fromUtf8(input.toUtf8().mid(tokens[index].begin)).trimmed();
    if (alter) return "ALTER " + kind + ' ' + scope + ' ' + body;
    if (kind=="RSMA" && tokens.value(index+2).text=="." &&
        design::unquote(tokens.value(index+1).text).compare(node.database,Qt::CaseInsensitive)!=0)
        fail("RSMA 与目标超级表必须在同一数据库");
    const auto aggregate=node.kind=="function" && wordAt(tokens,replace?3:1,"AGGREGATE");
    return "CREATE " + QString(existing?"OR REPLACE ":"") + (aggregate?"AGGREGATE ":"") +
        kind + ' ' + (kind=="RSMA"?tdengineIdentifier(node.object):scope) + ' ' + body;
}

QString tdengineSourceDrop(const CatalogNode& node) {
    return "DROP " + sourceType(node.kind) + ' ' + tdengineName(node);
}

QString tdengineFunctionCall(const SourceDefinition& source) {
    return "SELECT " + tdengineName(source.node) + "(input_column) FROM source_table;";
}

SourceDefinition readTdengineSource(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    SourceDefinition source;
    source.node=node;
    if (node.kind=="function") {
        const auto result=tdRead(db,tdengineDefinitionSql(node),cancel,2);
        complete(result);
        if (result.rows.size()!=1) fail("TDengine 未返回选定的 UDF");
        const auto& row=result.rows.front();
        source.sql=QString("-- TDengine UDF %1\n-- 输出类型 %2 · 写入字节 %3\n")
            .arg(node.object,row.value(1).toString(),row.value(2).toString()) + tdengineSourceTemplate(node);
        source.creationContext["tdengineFunctionSnapshot"]=QString("%1:%2:%3")
            .arg(row.value(1).toString(),row.value(2).toString(),row.value(4).toString());
    } else {
        const auto ddl=readDefinition(db,node,cancel);
        source.sql=ddl;
        if (node.kind=="tdRsma") {
            source.creationContext["tdengineDefinition"]=ddl;
            source.sql="-- 当前定义\n-- "+QString(ddl).replace("\n","\n-- ") +
                "\nALTER RSMA " + tdengineName(node) + " FUNCTION(AVG(new_column));";
        }
    }
    source.exists=true;
    return source;
}

SourceDesignResult applyTdengineSource(const ConnectionProfile& profile, const SourceDefinition& before,
                                      const CatalogNode& node, const QString& sql, bool remove,
                                      const Cancellation& cancel) {
    SourceDesignResult out;
    out.definition=before;
    try {
        if (profile.readOnly || profile.http.enabled || isSystemCatalogNode(driver,node))
            fail("此 TDengine 对象仅供查看");
        if (remove && !before.exists) fail("请选择已有对象");
        if (node.kind=="function" && !remove && !tdengineNativeClient(profile.tdWsLibrary))
            fail("请使用 libtaos 原生连接安装本地 UDF 文件。WebSocket 连接可查看、调用和删除已安装的函数。");
        const auto statement=remove ? tdengineSourceDrop(node)
            : tdengineSourceStatement(node,sql,before.exists);
        auto target=profile;
        if (node.kind!="function") target.database=node.database;
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        if (before.exists) {
            const auto current=readTdengineSource(*db,before.node,cancel);
            if (current.sql!=before.sql || current.creationContext!=before.creationContext)
                fail("TDengine 对象定义发生变化，请重新读取");
        }
        if (cancel->load()) { out.cancelled=true; return out; }
        const auto result=db->execute(statement,{1},cancel);
        if (result.cancelled || result.executionUnknown || cancel->load()) {
            out.partial=true;
            fail("TDengine 变更结果待确认，请刷新目录");
        }
        if (!result.error.isEmpty()) fail(result.error);
        out.applied=true;
        out.deleted=remove;
        if (remove) out.definition.exists=false;
        else {
            try { out.definition=readTdengineSource(*db,node,cancel); }
            catch (const std::exception& error) { out.refreshError=QString::fromUtf8(error.what()); }
        }
    } catch (const std::exception& error) {
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(error.what());
    }
    return out;
}

namespace {
void writeExport(QIODevice& output, const QByteArray& bytes, const TaskContext& task) {
    if (task.cancel->load()) fail("导出已停止");
    if (output.write(bytes)!=bytes.size()) fail(output.errorString());
}

void writeDdl(QIODevice& output, QString sql, const TaskContext& task) {
    sql=sql.trimmed();
    if (sql.endsWith(';')) sql.chop(1);
    if (sql.isEmpty()) fail("TDengine 未提供完整定义");
    writeExport(output,sql.toUtf8()+";\n\n",task);
}

bool optionalDirectoryUnavailable(const QString& error) {
    const auto text=error.toLower();
    return text.contains("not supported") || text.contains("only supported in enterprise") ||
           text.contains("not available in community") ||
           (text.contains("syntax error") && (text.contains("rsmas") || text.contains("streams") || text.contains("views")));
}

QVector<CatalogNode> exportDirectory(Database& db, const ConnectionProfile& profile, CatalogNode node,
                                    const QString& folder, const TaskContext& task, bool optional = false) {
    node.kind=folder;
    node.object.clear();
    const auto list=loadTdengineCatalog(db,profile,node,task.cancel);
    if (list.cancelled || task.cancel->load()) fail("导出已停止");
    if (optional && optionalDirectoryUnavailable(list.error)) return {};
    if (!list.error.isEmpty()) fail(list.error);
    if (list.truncated) fail("TDengine 对象目录超过导出上限");
    return list.nodes;
}

void emitViews(QIODevice& output, QMap<QString,QString> definitions, const QString& database,
               const TaskContext& task) {
    QMap<QString,QSet<QString>> dependencies;
    for (auto it=definitions.cbegin();it!=definitions.cend();++it) {
        const auto tokens=statementTokens(it.value());
        qsizetype position=0;
        while (position<tokens.size() && !wordAt(tokens,position,"AS")) ++position;
        if (position==tokens.size()) fail("无法解析 TDengine 视图定义："+it.key());
        const auto query=QString::fromUtf8(it.value().toUtf8().mid(tokens[position].end));
        namespace compiler=sql::compiler;
        compiler::LanguageOptions options;
        options.shouldStop=[cancel=task.cancel]{return cancel->load();};
        const auto compiled=compiler::compile(compiler::Dialect::Tdengine,query.toStdString(),options);
        if (!compiled->syntaxValid || compiled->model.roots.empty())
            fail("无法确认 TDengine 视图的依赖："+it.key());
        for (const auto& scope:compiled->model)
            for (const auto& table:scope.tables) {
                if (table.name.empty() || table.query || table.pseudo) continue;
                if (table.name.size()>1 && QString::fromStdString(table.name[table.name.size()-2])!=database) continue;
                const auto name=QString::fromStdString(table.name.back());
                if (definitions.contains(name)) dependencies[it.key()].insert(name);
            }
    }
    while (!definitions.isEmpty()) {
        auto next=definitions.cbegin();
        for (;next!=definitions.cend();++next) {
            const auto required=dependencies.value(next.key());
            if (std::none_of(required.cbegin(),required.cend(),[&](const auto& name){return definitions.contains(name);}))
                break;
        }
        if (next==definitions.cend()) fail("TDengine 视图存在未解析的依赖循环");
        const auto name=next.key();
        writeDdl(output,definitions.take(name),task);
    }
}

void exportRows(Database& db, QIODevice& output, const CatalogNode& node, const TaskContext& task, qint64& exported) {
    const auto schema=readTdengineTable(db,node,task.cancel,false);
    if (!physicalTable(schema.node)) return;
    QStringList projection, names, order;
    QueryResult types;
    for (const auto& column:schema.columns) {
        if (tdengineTag(column)) continue;
        projection<<tdengineIdentifier(column.name);
        names<<column.name;
        types.columnTypes<<column.type;
    }
    for (const auto key:primaryKeyColumns(schema)) order<<tdengineIdentifier(schema.columns[key].name);
    if (order.isEmpty()) fail("TDengine 未返回导出排序键");
    const auto target=tdengineName(node);
    for (qint64 offset=0;;) {
        auto page=tdRead(db,"SELECT "+projection.join(", ")+" FROM "+target+" ORDER BY "+
            order.join(", ")+QString(" LIMIT 250 OFFSET %1").arg(offset),task.cancel,250);
        complete(page);
        if (page.columns!=names) fail("TDengine 表字段在导出期间发生变化");
        page.columnTypes=types.columnTypes;
        writeExport(output,exportInsertRows(page,driver,node.database,node.object,task.cancel,false),task);
        offset+=page.rows.size();
        exported+=page.rows.size();
        if (task.report) task.report({exported,0,TaskUnit::Rows,"正在导出数据"});
        if (page.rows.size()<250) break;
    }
    const auto current=readTdengineTable(db,node,task.cancel,false);
    if (schema.node.key!=current.node.key || schema.columns!=current.columns) fail("TDengine 表在导出期间发生变化");
}
}

QString exportTdengineSql(const ConnectionProfile& profile, const CatalogNode& scope, const QString& path,
                         const TaskContext& task, bool withData) {
    try {
        if (isSystemCatalogNode(driver,scope) || (scope.kind!="database" && scope.kind!="table"))
            fail("请选择要导出的 TDengine 用户数据库或表");
        auto target=profile;
        target.database=scope.database;
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        writeExport(output,"-- Quesail TDengine SQL export\n\n",task);
        if (withData) writeExport(output,"-- This export reads pages from the active database.\n\n",task);
        QVector<CatalogNode> tables;
        QMap<QString,QString> views;
        if (scope.kind=="database") {
            writeDdl(output,readDefinition(*db,scope,task.cancel),task);
            writeDdl(output,"USE "+tdengineIdentifier(scope.database),task);
            tables=exportDirectory(*db,target,scope,"tdStables",task)+exportDirectory(*db,target,scope,"tables",task)+
                exportDirectory(*db,target,scope,"tdChildren",task);
            for (const auto& node:exportDirectory(*db,target,scope,"views",task,true))
                views[node.object]=readDefinition(*db,node,task.cancel);
        } else {
            const auto table=readTdengineTable(*db,scope,task.cancel,false);
            if (tableKind(table.node)=="CHILD_TABLE") {
                auto stable=table.node;
                stable.object=stable.name=table.node.tableProperties.value("tdengineStable").toString();
                stable.tableProperties["tdengineTableKind"]="SUPER_TABLE";
                tables<<stable;
            }
            tables<<table.node;
            if (withData && tableKind(table.node)=="SUPER_TABLE")
                for (const auto& child:exportDirectory(*db,target,scope,"tdChildren",task))
                    if (child.tableProperties.value("tdengineStable").toString()==scope.object) tables<<child;
        }
        // Physical tables and their supertables must exist before virtual relations.
        std::stable_sort(tables.begin(),tables.end(),[](const auto& left,const auto& right) {
            return tableKind(left).startsWith("VIRTUAL") < tableKind(right).startsWith("VIRTUAL");
        });
        for (const auto& node:tables) {
            writeDdl(output,readDefinition(*db,node,task.cancel),task);
            if (tableKind(node)!="SUPER_TABLE") continue;
            const auto schema=readTdengineTable(*db,node,task.cancel,true);
            const auto firstTag=std::find_if(schema.columns.cbegin(),schema.columns.cend(),tdengineTag);
            for (const auto& index:schema.objects) {
                // CREATE STABLE has already supplied the first tag's index.
                if (!index.protectedReason.isEmpty() || index.columns.size()!=1 ||
                    (firstTag!=schema.columns.cend() && index.columns.front()==firstTag->name)) continue;
                writeDdl(output,"CREATE INDEX "+tdengineIdentifier(index.name)+" ON "+tdengineName(node)+
                    " ("+tdengineIdentifier(index.columns.front())+")",task);
            }
        }
        qint64 exported=0;
        if (withData)
            for (const auto& node:tables)
                if (physicalTable(node)) exportRows(*db,output,node,task,exported);
        emitViews(output,std::move(views),scope.database,task);
        if (scope.kind=="database") {
            for (const auto& node:exportDirectory(*db,target,scope,"tdRsmas",task,true))
                writeDdl(output,readDefinition(*db,node,task.cancel),task);
            for (const auto& stream:exportDirectory(*db,target,scope,"tdStreams",task,true)) {
                const auto stored=tdRead(*db,"SELECT sql FROM information_schema.ins_streams"+scopeFilter(stream)+
                    " AND stream_name = "+tdString(stream.object),task.cancel,2);
                complete(stored);
                const auto sql=stored.rows.value(0).value(0).toString();
                if (sql.trimmed().startsWith("CREATE STREAM",Qt::CaseInsensitive)) writeDdl(output,sql,task);
            }
        }
        if (task.cancel->load()) fail("导出已停止");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
