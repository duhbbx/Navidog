#include "navidog/sqlserver_schema_export.hpp"
#include "navidog/sequence_design.hpp"
#include "navidog/source_design.hpp"
#include "navidog/sql.hpp"

#include <algorithm>
#include <set>
#include <QHash>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryFile>

namespace navidog {
namespace {
constexpr auto engine = DatabaseKind::SQLServer;
constexpr int maxObjects = 6000;
constexpr qint64 maxScriptBytes = 256 * 1024 * 1024;

[[noreturn]] void fail(const QString& error) { throw std::runtime_error(error.toStdString()); }

QueryResult checked(Database& database, const QString& statement, const Cancellation& cancel,
                    const QVector<QVariant>& parameters = {}, int maxRows = maxObjects) {
    if (cancel->load()) fail("操作已停止");
    const QueryLimits limits{maxRows, 16 * 1024 * 1024, 1048576};
    const auto result = parameters.isEmpty() ? database.execute(statement, limits, cancel)
        : database.executeBound(statement, parameters, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("SQL Server 目录超过完整导出上限。");
    return result;
}

QString ident(const QString& value) {
    if (value.isEmpty() || value.contains(QChar(0)) || value.contains('\r') || value.contains('\n'))
        fail("SQL Server 对象名称包含无法导出的字符。");
    return quoteIdentifier(value, engine);
}

QString textLiteral(QString text) { return "N'" + text.replace("'", "''") + "'"; }
QString qualified(const QString& schema, const QString& name) { return ident(schema) + '.' + ident(name); }

QString columnType(const QString& name, int bytes, int precision, int scale) {
    const auto type = name.toLower();
    if (type == "varchar" || type == "nvarchar" || type == "char" || type == "nchar" ||
        type == "binary" || type == "varbinary") {
        return ident(name) + "(" + (bytes < 0 ? QString("max") : QString::number(bytes / (type.startsWith('n') ? 2 : 1))) + ")";
    }
    if (type == "numeric" || type == "decimal")
        return ident(name) + QString("(%1,%2)").arg(precision).arg(scale);
    if (type == "time" || type == "datetime2" || type == "datetimeoffset")
        return ident(name) + QString("(%1)").arg(scale);
    if (type == "float") return ident(name) + QString("(%1)").arg(precision);
    return ident(name);
}

struct Object {
    int id = 0, parentId = 0;
    QString schema, name, type, modified;
    QString sqlName() const { return qualified(schema, name); }
};

QString unsupported(const Object& object, const QString& property) {
    return "对象 " + object.sqlName() + " 包含 " + property + "。请将该对象另行导出后缩小本次导出范围。";
}

QString tableStatement(Database& db, const Object& table, const Cancellation& cancel) {
    const auto properties = checked(db,
        "SELECT temporal_type,is_memory_optimized,is_filetable FROM sys.tables WHERE object_id=?", cancel, {table.id}, 2);
    if (properties.rows.size() != 1) fail("未能确认表 " + table.sqlName());
    const auto& options = properties.rows.front();
    if (options.value(0).toInt() || options.value(1).toBool() || options.value(2).toBool())
        fail(unsupported(table, "时态表、内存优化表或 FileTable 属性"));
    const auto fields = checked(db,
        "SELECT c.name,t.name,c.max_length,c.precision,c.scale,c.is_nullable,c.collation_name,c.is_computed,"
        "cc.definition,cc.is_persisted,dc.name,dc.definition,CONVERT(varchar(80),id.seed_value),"
        "CONVERT(varchar(80),id.increment_value),id.is_not_for_replication,c.is_rowguidcol,c.is_sparse,"
        "c.is_column_set,c.is_hidden,c.generated_always_type,c.xml_collection_id,c.is_filestream,c.encryption_type,"
        "t.is_user_defined,c.rule_object_id,c.default_object_id,c.is_masked "
        "FROM sys.columns c JOIN sys.types t ON t.user_type_id=c.user_type_id "
        "LEFT JOIN sys.computed_columns cc ON cc.object_id=c.object_id AND cc.column_id=c.column_id "
        "LEFT JOIN sys.default_constraints dc ON dc.object_id=c.default_object_id "
        "LEFT JOIN sys.identity_columns id ON id.object_id=c.object_id AND id.column_id=c.column_id "
        "WHERE c.object_id=? ORDER BY c.column_id", cancel, {table.id});
    if (fields.rows.isEmpty()) fail("未能读取表 " + table.sqlName() + " 的字段。");
    QStringList definitions;
    for (const auto& field : fields.rows) {
        const auto name = ident(field.value(0).toString());
        if (field.value(17).toBool() || field.value(18).toBool() || field.value(19).toInt() ||
            field.value(20).toInt() || field.value(21).toBool() || !field.value(22).isNull() ||
            field.value(23).toBool() || field.value(24).toInt() || field.value(26).toBool())
            fail(unsupported(table, "特殊字段 " + name));
        auto definition = "    " + name;
        if (field.value(7).toBool()) {
            const auto expression = field.value(8).toString();
            if (expression.isEmpty()) fail("未能读取计算字段 " + name + " 的表达式。");
            definition += " AS " + expression;
            if (field.value(9).toBool())
                definition += field.value(5).toBool() ? " PERSISTED" : " PERSISTED NOT NULL";
        } else {
            definition += ' ' + columnType(field.value(1).toString(), field.value(2).toInt(),
                                           field.value(3).toInt(), field.value(4).toInt());
            if (!field.value(6).isNull()) {
                static const QRegularExpression collationName("^[A-Za-z0-9_]+$");
                const auto collation = field.value(6).toString();
                if (!collationName.match(collation).hasMatch()) fail("字段 " + name + " 的排序规则无法导出。");
                definition += " COLLATE " + collation;
            }
            if (field.value(16).toBool()) definition += " SPARSE";
            if (!field.value(12).isNull()) {
                static const QRegularExpression signedInteger("^-?[0-9]{1,38}$");
                const auto seed = field.value(12).toString(), step = field.value(13).toString();
                if (!signedInteger.match(seed).hasMatch() || !signedInteger.match(step).hasMatch())
                    fail("标识列 " + name + " 的起点或步长无法导出。");
                definition += " IDENTITY(" + seed + "," + step + ")";
                if (field.value(14).toBool()) definition += " NOT FOR REPLICATION";
            }
            if (field.value(15).toBool()) definition += " ROWGUIDCOL";
            definition += field.value(5).toBool() ? " NULL" : " NOT NULL";
            if (!field.value(11).isNull())
                definition += " CONSTRAINT " + ident(field.value(10).toString()) + " DEFAULT " + field.value(11).toString();
            else if (field.value(25).toInt())
                fail(unsupported(table, "绑定到单独默认值对象的字段 " + name));
        }
        definitions << definition;
    }
    return "CREATE TABLE " + table.sqlName() + " (\n" + definitions.join(",\n") + "\n);";
}

struct PostDdl {
    QStringList create, disable;
};

PostDdl indexes(Database& db, const Object& target, const Cancellation& cancel) {
    const auto rows = checked(db,
        "SELECT i.index_id,i.name,i.type,i.is_unique,i.is_primary_key,i.is_unique_constraint,i.has_filter,i.filter_definition,"
        "i.is_disabled,i.ignore_dup_key,i.fill_factor,ic.key_ordinal,ic.is_descending_key,ic.is_included_column,c.name,"
        "i.is_padded,i.allow_row_locks,i.allow_page_locks "
        "FROM sys.indexes i LEFT JOIN sys.index_columns ic ON ic.object_id=i.object_id AND ic.index_id=i.index_id "
        "LEFT JOIN sys.columns c ON c.object_id=ic.object_id AND c.column_id=ic.column_id "
        "WHERE i.object_id=? AND i.index_id>0 AND i.is_hypothetical=0 "
        "ORDER BY i.index_id,ic.key_ordinal,ic.index_column_id", cancel, {target.id}, 12000);
    PostDdl result;
    int offset = 0;
    while (offset < rows.rows.size()) {
        const auto& row = rows.rows.at(offset);
        const auto type = row.value(2).toInt();
        const bool unique = row.value(3).toBool(), primary = row.value(4).toBool(), constraint = row.value(5).toBool();
        const auto name = ident(row.value(1).toString());
        if (type != 1 && type != 2) fail(unsupported(target, "高级索引 " + name));
        const auto direction = type == 1 ? QString("CLUSTERED") : QString("NONCLUSTERED");
        const auto filter = row.value(7).toString();
        if (row.value(6).toBool() && filter.isEmpty()) fail("未能读取筛选索引 " + name + " 的条件。");
        QStringList includes, keys;
        while (offset < rows.rows.size() && rows.rows.at(offset).value(0) == row.value(0)) {
            const auto& part = rows.rows.at(offset++);
            if (part.value(13).toBool()) includes << ident(part.value(14).toString());
            else if (part.value(11).toInt())
                keys << ident(part.value(14).toString()) + (part.value(12).toBool() ? " DESC" : " ASC");
        }
        if (keys.isEmpty()) fail("未能读取索引 " + name + " 的键。");
        QString ddl;
        if (primary || constraint) {
            ddl = "ALTER TABLE " + target.sqlName() + " ADD CONSTRAINT " + name +
                (primary ? " PRIMARY KEY " : " UNIQUE ") + direction;
        } else {
            ddl = QString(unique ? "CREATE UNIQUE " : "CREATE ") + direction + " INDEX " + name + " ON " + target.sqlName();
        }
        ddl += " (" + keys.join(", ") + ")";
        if (!includes.isEmpty()) ddl += " INCLUDE (" + includes.join(", ") + ")";
        if (!filter.isEmpty()) ddl += " WHERE " + filter;
        QStringList options;
        if (row.value(9).toBool()) options << "IGNORE_DUP_KEY = ON";
        if (row.value(10).toInt()) options << "FILLFACTOR = " + row.value(10).toString();
        if (row.value(15).toBool()) options << "PAD_INDEX = ON";
        if (!row.value(16).toBool()) options << "ALLOW_ROW_LOCKS = OFF";
        if (!row.value(17).toBool()) options << "ALLOW_PAGE_LOCKS = OFF";
        if (!options.isEmpty()) ddl += " WITH (" + options.join(", ") + ")";
        result.create << ddl + ";";
        if (row.value(8).toBool()) result.disable << "ALTER INDEX " + name + " ON " + target.sqlName() + " DISABLE;";
    }
    return result;
}

PostDdl constraints(Database& db, const Object& table, const Cancellation& cancel) {
    PostDdl result;
    const auto checks = checked(db,
        "SELECT name,definition,is_disabled,is_not_trusted,is_not_for_replication FROM sys.check_constraints "
        "WHERE parent_object_id=? ORDER BY object_id", cancel, {table.id});
    const auto add = [&](const QString& column, const QString& definition, bool disabled, bool untrusted) {
        const auto tableName = table.sqlName();
        result.create << "ALTER TABLE " + tableName + (untrusted || disabled ? " WITH NOCHECK ADD " : " WITH CHECK ADD ") +
            "CONSTRAINT " + column + ' ' + definition + ";";
        if (disabled) result.disable << "ALTER TABLE " + tableName + " NOCHECK CONSTRAINT " + column + ";";
    };
    for (const auto& row : checks.rows) {
        auto expression = row.value(1).toString();
        const auto constraint = ident(row.value(0).toString());
        if (expression.trimmed().isEmpty()) fail("未能读取检查约束 " + constraint + " 的条件。");
        if (!expression.startsWith('(')) expression = '(' + expression + ')';
        add(constraint, QString(row.value(4).toBool() ? "CHECK NOT FOR REPLICATION " : "CHECK ") + expression,
            row.value(2).toBool(), row.value(3).toBool());
    }
    const auto foreign = checked(db,
        "SELECT f.object_id,f.name,OBJECT_SCHEMA_NAME(f.referenced_object_id),OBJECT_NAME(f.referenced_object_id),"
        "c.name,r.name,f.delete_referential_action_desc,f.update_referential_action_desc,f.is_disabled,"
        "f.is_not_trusted,f.is_not_for_replication FROM sys.foreign_keys f JOIN sys.foreign_key_columns fc "
        "ON fc.constraint_object_id=f.object_id JOIN sys.columns c "
        "ON c.object_id=fc.parent_object_id AND c.column_id=fc.parent_column_id JOIN sys.columns r "
        "ON r.object_id=fc.referenced_object_id AND r.column_id=fc.referenced_column_id "
        "WHERE f.parent_object_id=? ORDER BY f.object_id,fc.constraint_column_id", cancel, {table.id}, 12000);
    for (int i = 0; i < foreign.rows.size();) {
        const auto& row = foreign.rows.at(i);
        QStringList fields, referenced;
        while (i < foreign.rows.size() && foreign.rows.at(i).value(0) == row.value(0)) {
            const auto& part = foreign.rows.at(i++);
            fields << ident(part.value(4).toString());
            referenced << ident(part.value(5).toString());
        }
        auto definition = "FOREIGN KEY (" + fields.join(", ") + ") REFERENCES " +
            qualified(row.value(2).toString(), row.value(3).toString()) + " (" + referenced.join(", ") + ") ON DELETE " +
            row.value(6).toString().replace('_', ' ') + " ON UPDATE " + row.value(7).toString().replace('_', ' ');
        if (row.value(10).toBool()) definition += " NOT FOR REPLICATION";
        add(ident(row.value(1).toString()), definition, row.value(8).toBool(), row.value(9).toBool());
    }
    return result;
}

struct Inventory {
    QVector<Object> objects;
    QStringList skipped;
};

Inventory inventory(Database& db, const QString& schema, const Cancellation& cancel) {
    auto sql = QString("SELECT o.object_id,o.parent_object_id,s.name,o.name,o.type,CONVERT(varchar(33),o.modify_date,126) "
        "FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE o.is_ms_shipped=0 "
        "AND s.name NOT IN (N'sys',N'INFORMATION_SCHEMA',N'guest') "
        "AND (o.parent_object_id=0 OR o.type IN ('TR','TA'))");
    QVector<QVariant> args;
    if (!schema.isEmpty()) {
        sql += " AND s.name=?";
        args << schema;
    }
    sql += " ORDER BY s.name,o.name,o.object_id";
    const auto rows = checked(db, sql, cancel, args);
    static const QSet<QString> supported{"U","V","P","FN","IF","TF","TR","SO","SN"};
    Inventory out;
    for (const auto& row : rows.rows) {
        Object item{row.value(0).toInt(), row.value(1).toInt(), row.value(2).toString(),
                    row.value(3).toString(), row.value(4).toString().trimmed(), row.value(5).toString()};
        if (supported.contains(item.type)) out.objects << item;
        else out.skipped << item.sqlName() + " (" + item.type + ")";
    }
    return out;
}

QVector<Object> dependencyOrder(Database& db, const Inventory& inventory, const Cancellation& cancel) {
    if (inventory.objects.isEmpty()) return {};
    QHash<int, int> positions;
    for (int i = 0; i < inventory.objects.size(); ++i) positions.insert(inventory.objects.at(i).id, i);
    const auto deps = checked(db,
        "SELECT DISTINCT CASE WHEN o.type='D' AND o.parent_object_id>0 THEN o.parent_object_id ELSE dep.referencing_id END,"
        "dep.referenced_id FROM sys.sql_expression_dependencies dep JOIN sys.objects o ON o.object_id=dep.referencing_id "
        "WHERE dep.referenced_id IS NOT NULL AND dep.referencing_class=1 AND dep.referenced_class=1 AND o.is_ms_shipped=0",
        cancel, {}, 40000);
    QHash<int, QSet<int>> required;
    for (const auto& edge : deps.rows) {
        const int from = edge.value(0).toInt(), to = edge.value(1).toInt();
        if (from != to && positions.contains(from) && positions.contains(to))
            required[from].insert(to);
    }
    for (const auto& object : inventory.objects)
        if (positions.contains(object.parentId)) required[object.id].insert(object.parentId);
    QHash<int, int> remaining;
    QHash<int, QVector<int>> followers;
    std::set<int> ready;
    for (int i = 0; i < inventory.objects.size(); ++i) {
        const auto id = inventory.objects.at(i).id;
        const auto parents = required.value(id);
        remaining[id] = parents.size();
        if (parents.isEmpty()) ready.insert(i);
        for (const auto parent : parents) followers[parent] << i;
    }
    QVector<Object> ordered;
    while (!ready.empty()) {
        if (cancel->load()) fail("操作已停止");
        const int index = *ready.begin();
        ready.erase(ready.begin());
        const auto& object = inventory.objects.at(index);
        ordered << object;
        for (const auto follower : followers.value(object.id))
            if (--remaining[inventory.objects.at(follower).id] == 0) ready.insert(follower);
    }
    if (ordered.size() != inventory.objects.size()) {
        for (const auto& object : inventory.objects)
            if (remaining.value(object.id) > 0)
                fail("检测到涉及 " + object.sqlName() + " 的循环依赖。请分批导出相关对象。");
    }
    return ordered;
}

QString createModule(QString source, const ConnectionProfile& profile, const Object& object) {
    const auto bytes = source.toUtf8();
    const auto parsed = sql::lex(std::string_view(bytes.constData(), bytes.size()), sql::Dialect::SQLServer);
    const auto begin = std::find_if(parsed.tokens.cbegin(), parsed.tokens.cend(), [](const auto& token) {
        return token.kind != sql::TokenKind::Comment;
    });
    if (!parsed.diagnostics.empty() || begin == parsed.tokens.cend() || begin->kind != sql::TokenKind::Word)
        fail("对象 " + object.sqlName() + " 的模块定义不完整。");
    const auto word = bytes.mid(begin->begin, begin->end - begin->begin).toUpper();
    if (word == "ALTER") {
        auto edited = bytes;
        edited.replace(begin->begin, begin->end - begin->begin, "CREATE");
        source = QString::fromUtf8(edited);
    } else if (word != "CREATE") {
        fail("对象 " + object.sqlName() + " 的模块定义无法转换为 CREATE。");
    }
    CatalogNode node;
    node.kind = object.type == "V" ? "view" : object.type == "P" ? "procedure"
        : object.type == "TR" ? "trigger" : "function";
    node.schema = object.schema;
    node.object = object.name;
    return rewriteSourceTarget(source, profile, node);
}

QStringList moduleStatements(Database& db, const ConnectionProfile& profile, const Object& object,
                              const Cancellation& cancel) {
    const auto info = checked(db,
        "SELECT m.definition,m.uses_ansi_nulls,m.uses_quoted_identifier,t.is_disabled,"
        "OBJECT_SCHEMA_NAME(o.parent_object_id),OBJECT_NAME(o.parent_object_id) "
        "FROM sys.sql_modules m JOIN sys.objects o ON o.object_id=m.object_id "
        "LEFT JOIN sys.triggers t ON t.object_id=o.object_id WHERE m.object_id=?", cancel, {object.id}, 2);
    if (info.rows.size() != 1 || info.rows.front().value(0).toString().trimmed().isEmpty())
        fail("无法读取 " + object.sqlName() + " 的完整定义。请检查权限和加密状态。");
    const auto& row = info.rows.front();
    QStringList output{
        QString("SET ANSI_NULLS ") + (row.value(1).toBool() ? "ON;" : "OFF;"),
        QString("SET QUOTED_IDENTIFIER ") + (row.value(2).toBool() ? "ON;" : "OFF;"),
        createModule(row.value(0).toString(), profile, object)
    };
    if (object.type == "TR" && row.value(3).toBool())
        output << "DISABLE TRIGGER " + object.sqlName() + " ON " +
            qualified(row.value(4).toString(), row.value(5).toString()) + ";";
    return output;
}

QString synonymStatement(Database& db, const Object& object, const Cancellation& cancel) {
    const auto result = checked(db, "SELECT base_object_name FROM sys.synonyms WHERE object_id=?",
        cancel, {object.id}, 2);
    const auto target = result.rows.value(0).value(0).toString();
    if (result.rows.size() != 1 || target.isEmpty()) fail("未能读取同义词 " + object.sqlName());
    return "CREATE SYNONYM " + object.sqlName() + " FOR " + target + ";";
}

QString sequenceStatement(Database& db, const ConnectionProfile& profile, const Object& object, const Cancellation& cancel) {
    CatalogNode node;
    node.kind = "sequence";
    node.name = node.object = object.name;
    node.database = profile.database;
    node.schema = object.schema;
    return readSequenceDefinition(db, profile, node, cancel).sql;
}
}

void writeSqlServerSchemaSql(Database& db, const ConnectionProfile& profile, const CatalogNode& scope,
                             QIODevice& output, const TaskContext& task) {
    if (profile.driver != engine || (scope.kind != "database" && scope.kind != "schema") || !output.isWritable())
        fail("请选择 SQL Server 数据库或 Schema 和可写入的 SQL 文件。");
    const auto database = scope.database.isEmpty() ? profile.database : scope.database;
    const auto schema = scope.kind == "schema" ? scope.schema : QString{};
    if (database.isEmpty() || (scope.kind == "schema" && schema.isEmpty()) || isSystemCatalogNode(engine, scope))
        fail("请选择完整的用户数据库或 Schema。");
    const auto server = checked(db,
        "SELECT DB_NAME(),CONVERT(int,SERVERPROPERTY('ProductMajorVersion')),CONVERT(int,SERVERPROPERTY('EngineEdition')), "
        "HAS_PERMS_BY_NAME(DB_NAME(),'DATABASE','VIEW DEFINITION')", task.cancel, {}, 2);
    const auto environment = server.rows.value(0);
    if (server.rows.size() != 1 || environment.value(0).toString() != database) fail("当前会话未打开选定的数据库。");
    if (environment.value(1).toInt() < 13 && environment.value(2).toInt() != 5)
        fail("此结构导出需要 SQL Server 2016 或更新版本。");
    if (!environment.value(3).toBool())
        fail("完整结构导出需要数据库的 VIEW DEFINITION 权限。");

    QStringList schemas;
    if (schema.isEmpty()) {
        const auto found = checked(db, "SELECT name FROM sys.schemas WHERE schema_id>4 AND schema_id<16384 "
            "AND name NOT IN (N'sys',N'INFORMATION_SCHEMA',N'guest') ORDER BY name", task.cancel);
        for (const auto& row : found.rows) schemas << row.value(0).toString();
    } else {
        const auto found = checked(db, "SELECT name FROM sys.schemas WHERE name=?", task.cancel, {schema}, 2);
        if (found.rows.size() != 1 || found.rows.front().value(0).toString() != schema)
            fail("Schema 已变化，请刷新目录。");
        schemas << schema;
    }
    const auto selected = inventory(db, schema, task.cancel);
    const auto ordered = dependencyOrder(db, selected, task.cancel);
    for (const auto& object : ordered)
        if (object.schema != "dbo" && !schemas.contains(object.schema)) schemas << object.schema;

    qint64 written = 0;
    const auto write = [&](const QString& entry) {
        if (task.cancel->load()) fail("操作已停止");
        const auto bytes = entry.toUtf8();
        if (written + bytes.size() > maxScriptBytes) fail("导出超过 256 MiB，请按 Schema 分批导出。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        written += bytes.size();
    };
    const auto batch = [&](const QString& sql) {
        if (!sql.trimmed().isEmpty()) write(sql.trimmed() + "\nGO\n\n");
    };
    write("-- Navidog SQL Server 结构导出\n-- 源范围 " + ident(database) +
        (schema.isEmpty() ? QString{} : "." + ident(schema)) +
        "\n-- 在目标数据库执行。文件包含支持的对象结构。跨范围依赖需提前准备。"
        "\n-- 数据、账户授权、分区和文件组配置需另行迁移。\n\n");
    for (const auto& omitted : selected.skipped) write("-- 本次未导出的对象 " + omitted + "\n");
    for (const auto& name : schemas) {
        if (name == "dbo") continue;
        const auto statement = "CREATE SCHEMA " + ident(name) + " AUTHORIZATION [dbo]";
        batch("IF SCHEMA_ID(" + textLiteral(name) + ") IS NULL EXEC(" + textLiteral(statement) + ");");
    }

    const auto setIndexOptions = [&] {
        batch("SET ANSI_NULLS, ANSI_PADDING, ANSI_WARNINGS, ARITHABORT, CONCAT_NULL_YIELDS_NULL, QUOTED_IDENTIFIER ON;\n"
              "SET NUMERIC_ROUNDABORT OFF;");
    };
    setIndexOptions();
    for (int i = 0; i < ordered.size(); ++i) {
        const auto& object = ordered.at(i);
        if (object.type == "U") {
            setIndexOptions();
            batch(tableStatement(db, object, task.cancel));
        } else if (object.type == "SO") batch(sequenceStatement(db, profile, object, task.cancel));
        else if (object.type == "SN") batch(synonymStatement(db, object, task.cancel));
        else {
            for (const auto& sql : moduleStatements(db, profile, object, task.cancel)) batch(sql);
        }
        if (task.report) task.report({i + 1, ordered.size(), TaskUnit::Items, "正在导出对象结构"});
    }

    setIndexOptions();
    QStringList disableIndexes, disableConstraints;
    for (const auto& object : ordered) {
        if (object.type != "U" && object.type != "V") continue;
        const auto ddl = indexes(db, object, task.cancel);
        for (const auto& sql : ddl.create) batch(sql);
        disableIndexes << ddl.disable;
    }
    for (const auto& object : ordered) {
        if (object.type != "U") continue;
        const auto ddl = constraints(db, object, task.cancel);
        for (const auto& sql : ddl.create) batch(sql);
        disableConstraints << ddl.disable;
        const auto comments = checked(db,
            "SELECT c.name,CONVERT(nvarchar(4000),ep.value) FROM sys.extended_properties ep "
            "LEFT JOIN sys.columns c ON c.object_id=ep.major_id AND c.column_id=ep.minor_id "
            "WHERE ep.class=1 AND ep.major_id=? AND ep.name=N'MS_Description' ORDER BY ep.minor_id",
            task.cancel, {object.id});
        for (const auto& row : comments.rows) {
            if (row.value(1).isNull()) continue;
            auto sql = "EXEC sys.sp_addextendedproperty @name=N'MS_Description', @value=" + textLiteral(row.value(1).toString()) +
                ", @level0type=N'SCHEMA', @level0name=" + textLiteral(object.schema) +
                ", @level1type=N'TABLE', @level1name=" + textLiteral(object.name);
            if (!row.value(0).isNull()) sql += ", @level2type=N'COLUMN', @level2name=" + textLiteral(row.value(0).toString());
            batch(sql + ";");
        }
    }
    for (const auto& sql : disableConstraints) batch(sql);
    for (const auto& sql : disableIndexes) batch(sql);
    const auto latest = inventory(db, schema, task.cancel);
    if (latest.skipped != selected.skipped || latest.objects.size() != selected.objects.size() ||
        !std::equal(latest.objects.cbegin(), latest.objects.cend(), selected.objects.cbegin(),
            [](const auto& a, const auto& b) {
                return a.id == b.id && a.schema == b.schema && a.name == b.name && a.type == b.type && a.modified == b.modified;
            }))
        fail("导出期间对象结构发生变化，请重新导出。");
}

QString exportSqlServerSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope, const QString& destination,
                                 const TaskContext& task) {
    try {
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.navidog-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        auto connection = profile;
        if (!scope.database.isEmpty()) connection.database = scope.database;
        connection.advanced.initialSql.clear();
        const auto db = connectDatabase(connection);
        writeSqlServerSchemaSql(*db, connection, scope, staging, task);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
