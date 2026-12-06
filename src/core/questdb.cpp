#include "navidog/questdb.hpp"
#include "table_design_internal.hpp"

#include <QRegularExpression>
#include <QSet>

namespace navidog {
namespace {
using K = DatabaseKind;
using design::fail;

QString identifier(const QString& name) {
    design::name(name);
    if (name.contains(QChar(0))) fail("QuestDB 标识符不能包含空字符");
    return quoteIdentifier(name, K::QuestDb);
}

QString textLiteral(QString value) {
    if (value.contains(QChar(0))) fail("QuestDB 文本不能包含空字符");
    return "'" + value.replace("'", "''") + "'";
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel, int maxRows = 5000) {
    const auto result = db.execute(sql, {maxRows, 8 * 1024 * 1024, 1024 * 1024, true}, cancel);
    if (result.cancelled || cancel->load()) fail("QuestDB 操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    return result;
}

void requireComplete(const QueryResult& result) {
    if (result.truncated || result.cellTruncated) fail("QuestDB 元数据返回不完整");
}

int column(const QueryResult& result, const QString& name, bool required = true) {
    for (int index = 0; index < result.columns.size(); ++index)
        if (result.columns.at(index).compare(name, Qt::CaseInsensitive) == 0) return index;
    if (required) fail("QuestDB 元数据缺少字段 " + name);
    return -1;
}

bool truth(const QVariant& value) {
    const auto text = value.toString().toLower();
    return text == "true" || text == "t" || text == "1";
}

QString relationKind(const QVector<QVariant>& row, int type, int materialized) {
    // QuestDB 9.1 exposes the materialized flag. Later versions also identify
    // ordinary views and live views in the native table type.
    if (type < 0) return truth(row.value(materialized)) ? "materializedView" : "table";
    const auto value = row.value(type).toString();
    if (value == "T") return "table";
    if (value == "V") return "view";
    if (value == "M") return "materializedView";
    return {};
}

CatalogNode catalogChild(const CatalogNode& parent, const QString& kind, const QString& name) {
    CatalogNode node;
    node.kind = kind;
    node.name = name;
    node.database = parent.database;
    node.object = parent.object;
    return node;
}

QString questType(const TableColumn& field) {
    const auto type = field.type.toUpper().simplified();
    static const QRegularExpression nativeType(
        R"(^(BOOLEAN|BYTE|SHORT|CHAR|INT|LONG|FLOAT|DOUBLE|DATE|TIMESTAMP|TIMESTAMP_NS|STRING|SYMBOL|VARCHAR|BINARY|UUID|LONG128|LONG256|IPV4|INTERVAL|GEOHASH\s*\([0-9]{1,2}[BC]\)|DECIMAL\s*\([0-9]{1,2}(?:\s*,\s*[0-9]{1,2})?\)|DOUBLE(?:\[\]){1,32})$)");
    if (!nativeType.match(type).hasMatch()) fail("请选择支持的 QuestDB 字段类型：" + type);
    if (!field.defaultExpression.isEmpty() || field.autoIncrement || field.primaryKey ||
        !field.generatedExpression.isEmpty() || !field.collation.isEmpty() || !field.comment.isEmpty())
        fail("QuestDB 字段不支持选定的默认值、关系约束或附加属性");
    return type;
}

QString columnDefinition(const TableColumn& field) {
    return identifier(field.name) + ' ' + questType(field);
}

const TableColumn* findColumn(const TableDefinition& table, const QString& name) {
    const auto match = std::find_if(table.columns.cbegin(), table.columns.cend(),
        [&](const auto& field) { return field.name.compare(name, Qt::CaseInsensitive) == 0; });
    return match == table.columns.cend() ? nullptr : &*match;
}

QString indexColumn(const TableObject& index, const TableDefinition& table) {
    if (index.kind != TableObjectKind::Index || index.unique || index.constraint || !index.predicate.isEmpty() ||
        !index.comment.isEmpty() || !index.tablespace.isEmpty()) fail("QuestDB 支持字段级的非唯一索引");
    const auto keys = index.columns.isEmpty() ? parseIdentifierList(index.expression, K::QuestDb) : index.columns;
    if (keys.size() == 1) {
        if (const auto* field = findColumn(table, keys.first())) return field->name;
        const auto renamed = std::find_if(table.columns.cbegin(),table.columns.cend(),
            [&](const auto& field) { return field.originalName == keys.first(); });
        if (renamed != table.columns.cend()) return renamed->name;
    }
    fail("请选择一个有效的 QuestDB 索引字段");
}

QString addIndexClause(const TableObject& index, const TableDefinition& table) {
    const auto name = indexColumn(index, table);
    const auto& field = *findColumn(table, name);
    const auto method = index.method.trimmed().toUpper();
    if (method.isEmpty() || method == "BITMAP") {
        if (questType(field) != "SYMBOL") fail("QuestDB 位图索引需要 SYMBOL 字段");
        return identifier(name) + " ADD INDEX";
    }
    fail("此设计器支持 QuestDB 的 SYMBOL 位图索引");
}

QString dedupMode(const QString& ddl) {
    const auto tokens = design::tokens(ddl, K::QuestDb);
    for (qsizetype i = 0; i + 2 < tokens.size(); ++i)
        if (tokens[i].kind == sql::TokenKind::Word && tokens[i].text.compare("DEDUP", Qt::CaseInsensitive) == 0 &&
            tokens[i + 1].text.compare("SKIP", Qt::CaseInsensitive) == 0 &&
            tokens[i + 2].text.compare("KEYS", Qt::CaseInsensitive) == 0) return "SKIP";
    return "UPSERT";
}

QStringList dedupColumns(const TableDefinition& table) {
    QStringList out;
    for (const auto& field : table.columns)
        if (questDbDedupKey(field)) out << field.name;
    return out;
}

QString designatedColumn(const TableDefinition& table) {
    QString name;
    for (const auto& field : table.columns) {
        if (!questDbDesignated(field)) continue;
        if (!name.isEmpty() || (questType(field) != "TIMESTAMP" && questType(field) != "TIMESTAMP_NS"))
            fail("请选择一个时间戳字段作为指定时间戳");
        name = field.name;
    }
    return name;
}

QString partitioning(const TableDefinition& table) {
    const auto selected = table.engine.trimmed().toUpper();
    const QSet<QString> units{"NONE","HOUR","DAY","WEEK","MONTH","YEAR"};
    if (!selected.isEmpty() && !units.contains(selected)) fail("请选择支持的 QuestDB 分区粒度");
    return selected.isEmpty() ? QString("NONE") : selected;
}

QString writeMode(const TableDefinition& table, const QString& partition) {
    const auto mode = table.rowFormat.trimmed().toUpper();
    if (!mode.isEmpty() && mode != "WAL" && mode != "BYPASS WAL") fail("请选择正确的 QuestDB 写入模式");
    if (partition == "NONE" && mode == "WAL") fail("WAL 表需要指定时间戳和分区");
    return mode.isEmpty() && partition != "NONE" ? QString("WAL") : mode;
}

QString makeTable(const TableDefinition& table) {
    QStringList definitions;
    for (const auto& field : table.columns) definitions << columnDefinition(field);
    auto sql = "CREATE TABLE " + questDbName(table.node) + " (\n    " + definitions.join(",\n    ") + "\n)";
    const auto timestamp = designatedColumn(table);
    const auto partition = partitioning(table);
    const auto mode = writeMode(table, partition);
    const auto keys = dedupColumns(table);
    if (!timestamp.isEmpty()) sql += " TIMESTAMP(" + identifier(timestamp) + ')';
    if (partition != "NONE") {
        if (timestamp.isEmpty()) fail("请为分区表设置指定时间戳");
        sql += " PARTITION BY " + partition;
    }
    if (!mode.isEmpty()) sql += ' ' + mode;
    if (!keys.isEmpty()) {
        if (mode != "WAL" || !keys.contains(timestamp)) fail("去重需要 WAL，且去重键必须包含指定时间戳");
        sql += " DEDUP UPSERT KEYS(" + formatIdentifierList(keys, K::QuestDb) + ')';
    }
    return sql;
}
}

QString questDbRelease(const QString& build) {
    static const QRegularExpression release(R"(\bQuestDB\s+(?:Enterprise\s+)?v?([0-9]+\.[0-9]+(?:\.[0-9]+)?(?:[-+][A-Za-z0-9._-]+)?))",
                                             QRegularExpression::CaseInsensitiveOption);
    return release.match(build).captured(1);
}

bool questDbDesignated(const TableColumn& field) {
    return field.attributes == "questDesignated" || field.attributes == "questDesignatedDedup";
}

bool questDbDedupKey(const TableColumn& field) {
    return field.attributes == "questDedup" || field.attributes == "questDesignatedDedup";
}

void setQuestDbColumnStorage(TableColumn& field, bool time, bool dedup) {
    field.attributes = time && dedup ? "questDesignatedDedup" : time ? "questDesignated" : dedup ? "questDedup" : "";
    field.nullable = !time;
}

QString questDbName(const CatalogNode& node) {
    return identifier(node.object);
}

QString questDbInsertLiteral(const QVariant& value, const QString& declaration) {
    if (!value.isValid() || value.isNull()) return "NULL";
    auto type = declaration.trimmed().toUpper();
    if (value.userType()==QMetaType::QByteArray || type=="BINARY" || type=="BYTEA")
        fail("QuestDB 的 PGWire SQL 导出不支持二进制字段");
    const auto text = value.toString();
    if (type=="BOOLEAN" || type=="BOOL" || value.userType()==QMetaType::Bool) {
        if (truth(value)) return "true";
        if (QStringList{"f","false","0"}.contains(text.toLower())) return "false";
        fail("QuestDB 布尔字段格式无效");
    }
    const auto base = type.section('(',0,0).trimmed();
    const QSet<QString> numeric{"BYTE","SHORT","INT","INTEGER","SMALLINT","BIGINT","LONG",
                                "FLOAT","REAL","DOUBLE","DOUBLE PRECISION","DECIMAL","NUMERIC"};
    if (numeric.contains(base)) {
        static const QRegularExpression number(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?$)");
        if (!number.match(text).hasMatch()) fail("QuestDB 数值字段无法生成可回放的 SQL");
        if (base=="DECIMAL" || base=="NUMERIC") {
            if (base=="DECIMAL" && type.contains('(')) {
                TableColumn field;
                field.type = type;
                return "CAST(" + textLiteral(text) + " AS " + questType(field) + ')';
            }
            return "CAST(" + textLiteral(text) + " AS DECIMAL)";
        }
        return text;
    }
    if (type=="TIMESTAMP WITHOUT TIME ZONE") type="TIMESTAMP";
    if (type=="TIMESTAMP" || type=="TIMESTAMP_NS" || type=="DATE" || type=="IPV4" ||
        type=="UUID" || type=="LONG128" || type=="LONG256" || type.startsWith("GEOHASH")) {
        TableColumn field;
        field.type = type;
        return "CAST(" + textLiteral(text) + " AS " + questType(field) + ')';
    }
    if (type.isEmpty() || type=="STRING" || type=="SYMBOL" || type=="TEXT" || type.startsWith("VARCHAR") ||
        type=="CHAR" || type.startsWith("CHARACTER VARYING"))
        return textLiteral(text);
    fail("QuestDB 暂不能生成此字段的 SQL 值：" + declaration);
}

QString questDbDedupRestoreSql(const TableDefinition& table, const CatalogNode& destination) {
    if (!table.node.tableProperties.value("questDbDedup").toBool()) return {};
    const auto keys = dedupColumns(table);
    if (keys.isEmpty() || table.rawSql.isEmpty()) fail("无法完整核对 QuestDB 表的去重方式");
    return "ALTER TABLE " + questDbName(destination) + " DEDUP ENABLE " +
        dedupMode(table.rawSql) + " KEYS(" + formatIdentifierList(keys,K::QuestDb) + ')';
}

QString questDbDefinitionSql(const CatalogNode& node) {
    if (node.kind == "table") return "SHOW CREATE TABLE " + questDbName(node);
    if (node.kind == "view") return "SHOW CREATE VIEW " + questDbName(node);
    if (node.kind == "materializedView") return "SHOW CREATE MATERIALIZED VIEW " + questDbName(node);
    if (node.kind == "column") return "SHOW COLUMNS FROM " + questDbName(node);
    if (node.kind == "index") return "SHOW CREATE TABLE " + questDbName(node);
    return {};
}

CatalogResult loadQuestDbCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& parent,
                                 const Cancellation& cancel) {
    CatalogResult out;
    try {
        if (cancel->load()) { out.cancelled = true; return out; }
        if (parent.kind == "connection") {
            auto root = parent;
            root.database = profile.database;
            for (const auto& [kind, label] : {std::pair{"tables","表"}, {"views","视图"}, {"materializedViews","物化视图"}})
                out.nodes << catalogChild(root, kind, label);
            auto info = catalogChild(root, "nativeWireInfo", "服务信息");
            info.expandable = false;
            info.detail = db.serverVersion();
            out.nodes << info;
        } else if (parent.kind == "tables" || parent.kind == "views" || parent.kind == "materializedViews") {
            const auto kind = parent.kind == "tables" ? "table" : parent.kind == "views" ? "view" : "materializedView";
            const auto result = read(db, "SELECT * FROM tables() ORDER BY table_name", cancel);
            out.truncated = result.truncated || result.cellTruncated;
            const auto nameCol = column(result, "table_name");
            const auto typeCol = column(result, "table_type", false);
            const auto materialized = column(result, "matView", false);
            for (const auto& row : result.rows) {
                if (relationKind(row, typeCol, materialized) != kind) continue;
                const auto name = row.value(nameCol).toString();
                if (name.isEmpty()) continue;
                auto node = catalogChild(parent, kind, name);
                node.object = name;
                node.detail = parent.kind == "tables" ? "BASE_TABLE" :
                    parent.kind == "views" ? "VIEW" : "MATERIALIZED_VIEW";
                out.nodes << node;
            }
        } else if (parent.kind == "table" || parent.kind == "view" || parent.kind == "materializedView") {
            out.nodes << catalogChild(parent, "columns", "字段");
            out.nodes.back().detail = parent.kind;
            if (parent.kind == "table") out.nodes << catalogChild(parent, "indexes", "索引");
        } else if (parent.kind == "columns" || parent.kind == "indexes") {
            auto object = parent;
            object.kind = parent.detail == "view" ? "view" : parent.detail == "materializedView" ? "materializedView" : "table";
            const auto table = readQuestDbTable(db, object, cancel, false);
            if (parent.kind == "columns") {
                for (const auto& field : table.columns) {
                    auto node = catalogChild(parent, "column", field.name);
                    node.key = field.name;
                    node.detail = field.type;
                    if (questDbDesignated(field)) node.detail += " · 指定时间戳";
                    node.expandable = false;
                    out.nodes << node;
                }
            } else {
                for (const auto& index : table.objects) {
                    auto node = catalogChild(parent, "index", index.name);
                    node.key = index.name;
                    node.detail = index.method;
                    node.expandable = false;
                    out.nodes << node;
                }
            }
        }
    } catch (const std::exception& error) {
        out.cancelled = cancel->load();
        if (!out.cancelled) out.error = QString::fromUtf8(error.what());
    }
    return out;
}

TableDefinition readQuestDbTable(Database& db, const CatalogNode& node, const Cancellation& cancel, bool details) {
    TableDefinition table;
    table.node = node;
    table.exists = true;
    if (node.kind == "view") {
        const auto result = read(db, "SELECT * FROM " + questDbName(node) + " LIMIT 0", cancel, 1);
        requireComplete(result);
        for (int index = 0; index < result.columns.size(); ++index) {
            TableColumn field;
            field.name = field.originalName = result.columns.at(index);
            field.type = result.columnTypes.value(index);
            table.columns << field;
        }
    } else {
        const auto result = read(db, "SELECT * FROM table_columns(" + textLiteral(node.object) + ')', cancel);
        requireComplete(result);
        const auto fieldName = column(result, "column");
        const auto fieldType = column(result, "type");
        const auto fieldIndex = column(result, "indexed", false);
        const auto indexType = column(result, "indexType", false);
        const auto fieldTime = column(result, "designated", false);
        const auto fieldDedup = column(result, "upsertKey", false);
        for (const auto& row : result.rows) {
            TableColumn field;
            field.name = field.originalName = row.value(fieldName).toString();
            field.type = row.value(fieldType).toString().toUpper();
            const bool time = truth(row.value(fieldTime));
            const bool dedup = truth(row.value(fieldDedup));
            setQuestDbColumnStorage(field, time, dedup);
            table.columns << field;
            if (truth(row.value(fieldIndex))) {
                TableObject index;
                index.originalName = index.name = field.name;
                index.columns = QStringList{field.name};
                index.expression = formatIdentifierList(index.columns, K::QuestDb);
                index.method = row.value(indexType).toString().toUpper();
                if (index.method.isEmpty()) index.method = "BITMAP";
                if (index.method != "BITMAP") index.protectedReason = "请通过 QuestDB 原生 SQL 管理此索引";
                table.objects << index;
            }
        }
    }
    if (table.columns.isEmpty()) fail("QuestDB 未返回对象字段");
    if (node.kind == "table") {
        const auto settings = read(db, "SELECT * FROM tables() WHERE table_name = " +
                                       textLiteral(node.object), cancel, 2);
        requireComplete(settings);
        if (settings.rows.size() != 1) fail("QuestDB 未返回表的存储设置");
        const auto& settingsRow = settings.rows.front();
        if (relationKind(settingsRow, column(settings, "table_type", false),
                         column(settings, "matView", false)) != "table")
            fail("QuestDB 表已变化，请重新加载目录");
        table.node.key = settingsRow.value(column(settings, "id")).toString();
        if (table.node.key.isEmpty()) fail("QuestDB 未返回表标识");
        table.engine = settingsRow.value(column(settings, "partitionBy")).toString().toUpper();
        table.rowFormat = truth(settingsRow.value(column(settings, "walEnabled"))) ? "WAL" : "BYPASS WAL";
        table.node.tableProperties["questDbDedup"] = truth(settingsRow.value(column(settings, "dedup")));
    }
    if (details) {
        const auto result = read(db, questDbDefinitionSql(node), cancel, 1);
        requireComplete(result);
        table.rawSql = result.rows.value(0).value(0).toString();
        if (table.rawSql.isEmpty()) fail("QuestDB 未返回对象定义");
        table.detailsLoaded = true;
    }
    return table;
}

QStringList questDbTableChanges(const TableDefinition& before, const TableDefinition& after) {
    const auto table = questDbName(after.node);
    const auto alter = "ALTER TABLE " + table + ' ';
    if (after.columns.isEmpty() || !after.comment.isEmpty() || !after.primaryKeyName.isEmpty())
        fail("请填写 QuestDB 表字段并移除通用主键和注释属性");
    QSet<QString> names, sources, indexes;
    for (const auto& field : after.columns) {
        columnDefinition(field);
        const auto key = field.name.toCaseFolded();
        if (names.contains(key)) fail("QuestDB 字段名重复：" + field.name);
        names.insert(key);
        if (!field.originalName.isEmpty()) {
            if (!findColumn(before, field.originalName) || sources.contains(field.originalName.toCaseFolded()))
                fail("QuestDB 原字段已变化，请重新读取表");
            sources.insert(field.originalName.toCaseFolded());
        }
    }
    for (const auto& index : after.objects) {
        const auto name = indexColumn(index, after).toCaseFolded();
        if (indexes.contains(name)) fail("每个字段只能创建一个 QuestDB 索引");
        indexes.insert(name);
    }
    if (!before.exists) {
        QStringList sql{makeTable(after)};
        for (const auto& index : after.objects) sql << alter + "ALTER COLUMN " + addIndexClause(index, after);
        return sql;
    }
    if (before.node.object != after.node.object || partitioning(before) != partitioning(after) ||
        writeMode(before, partitioning(before)) != writeMode(after, partitioning(after)))
        fail("QuestDB 已有表的名称、分区或写入模式需通过对应的原生操作修改");
    const auto oldTimestamp = designatedColumn(before);
    const auto timestamp = designatedColumn(after);
    const auto* timeField = findColumn(after, timestamp);
    if ((!oldTimestamp.isEmpty() && (!timeField || timeField->originalName != oldTimestamp)) ||
        (oldTimestamp.isEmpty() && !timestamp.isEmpty()))
        fail("QuestDB 指定时间戳不能直接更换");
    QStringList sql;
    const auto newKeys = dedupColumns(after);
    const auto oldKeys = dedupColumns(before);
    QStringList oldKeysRenamed;
    for (const auto& old : oldKeys) {
        const auto match = std::find_if(after.columns.cbegin(), after.columns.cend(),
            [&](const auto& field) { return field.originalName == old; });
        if (match != after.columns.cend()) oldKeysRenamed << match->name;
    }
    const bool changeDedup = newKeys != oldKeysRenamed || oldKeysRenamed.size() != oldKeys.size();
    if (changeDedup && !oldKeys.isEmpty() && oldKeysRenamed.size() != oldKeys.size())
        sql << alter + "DEDUP DISABLE";
    for (const auto& index : before.objects) {
        const auto old = indexColumn(index, before);
        const auto replacement = std::find_if(after.objects.cbegin(), after.objects.cend(),
            [&](const auto& item) { return item.originalName == index.name && item == index; });
        if (replacement == after.objects.cend()) {
            if (!index.protectedReason.isEmpty()) fail(index.protectedReason);
            if (sources.contains(old.toCaseFolded()))
                sql << alter + "ALTER COLUMN " + identifier(old) + " DROP INDEX";
        }
    }
    for (const auto& field : before.columns)
        if (!sources.contains(field.name.toCaseFolded())) sql << alter + "DROP COLUMN " + identifier(field.name);
    for (const auto& field : after.columns) {
        if (field.originalName.isEmpty()) continue;
        const auto& original = *findColumn(before, field.originalName);
        if (field.name != original.name) {
            const auto* conflict = findColumn(before, field.name);
            if (conflict && conflict->name != original.name && sources.contains(conflict->name.toCaseFolded()))
                fail("请分步执行相互冲突的字段改名");
            sql << alter + "RENAME COLUMN " + identifier(original.name) + " TO " + identifier(field.name);
        }
        if (questType(field) != questType(original)) {
            if (questDbDesignated(original)) fail("QuestDB 指定时间戳的类型不能直接修改");
            sql << alter + "ALTER COLUMN " + identifier(field.name) + " TYPE " + questType(field);
        }
    }
    for (const auto& field : after.columns)
        if (field.originalName.isEmpty()) sql << alter + "ADD COLUMN " + columnDefinition(field);
    for (const auto& index : after.objects) {
        const auto original = std::find_if(before.objects.cbegin(), before.objects.cend(),
            [&](const auto& item) { return item.name == index.originalName && item == index; });
        if (original == before.objects.cend()) sql << alter + "ALTER COLUMN " + addIndexClause(index, after);
    }
    if (changeDedup && !newKeys.isEmpty()) {
        if (writeMode(after, partitioning(after)) != "WAL" || !newKeys.contains(timestamp))
            fail("去重需要 WAL，且去重键必须包含指定时间戳");
        sql << alter + "DEDUP ENABLE " + dedupMode(before.rawSql) +
            " KEYS(" + formatIdentifierList(newKeys, K::QuestDb) + ')';
    } else if (changeDedup && !oldKeys.isEmpty() && oldKeysRenamed.size() == oldKeys.size()) {
        sql << alter + "DEDUP DISABLE";
    }
    return sql;
}

QString questDbViewTemplate(const CatalogNode& node) {
    if (node.kind == "view") return "CREATE VIEW " + questDbName(node) + " AS (\n    SELECT 1 AS value\n);";
    return "CREATE MATERIALIZED VIEW " + questDbName(node) +
        " AS (\n    SELECT ts, avg(value) AS average_value FROM source_table SAMPLE BY 1h\n) PARTITION BY DAY;";
}

namespace {
struct ViewHeader {
    QString verb, refresh;
    QByteArray suffix, definition;
};

ViewHeader viewHeader(const QString& source, const CatalogNode& node, bool materialized) {
    const auto raw = source.toUtf8();
    std::string error;
    if (!sql::isSingleStatement(raw.toStdString(), sql::Dialect::QuestDb, error))
        fail("QuestDB 视图设计只接受一条完整的定义语句");
    auto tokens = design::tokens(source,K::QuestDb);
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind == sql::TokenKind::Comment;
    }),tokens.end());
    const auto word = [&](int offset) {
        return offset < tokens.size() && tokens.at(offset).kind == sql::TokenKind::Word ?
            tokens.at(offset).text.toUpper() : QString{};
    };
    int i = 1;
    ViewHeader result;
    result.verb = word(0);
    if (result.verb != "CREATE" && result.verb != "ALTER") fail("请选择 CREATE VIEW 或 ALTER VIEW 定义");
    if (result.verb == "CREATE" && word(i) == "OR" && word(i+1) == "REPLACE") {
        result.verb = "REPLACE";
        i += 2;
    }
    if (materialized && word(i++) != "MATERIALIZED") fail("请选择物化视图定义");
    if (word(i++) != "VIEW") fail("请选择视图定义");
    if (result.verb == "CREATE" && word(i) == "IF" && word(i+1) == "NOT" && word(i+2) == "EXISTS") i += 3;
    if (i >= tokens.size() || (tokens[i].kind != sql::TokenKind::Word &&
        tokens[i].kind != sql::TokenKind::Identifier && tokens[i].kind != sql::TokenKind::String))
        fail("QuestDB 视图定义缺少对象名称");
    if (design::unquote(tokens[i].text).compare(node.object,Qt::CaseInsensitive)!=0)
        fail("定义中的视图名称与当前对象不符");
    const int afterName = tokens[i++].end;
    const int suffixStart = i;
    auto suffix = raw.mid(afterName).trimmed();
    if (suffix.endsWith(';')) suffix.chop(1);
    result.suffix = suffix.trimmed();
    if (materialized && result.verb == "CREATE") {
        int as = -1;
        int refresh = -1;
        for (;i < tokens.size(); ++i) {
            if (word(i) == "REFRESH" && refresh < 0) refresh = i;
            if (word(i) == "AS") { as = i; break; }
        }
        if (as < 0) fail("物化视图定义缺少 AS 查询");
        result.definition = raw.mid(afterName, refresh < 0 ? tokens[as].begin - afterName :
                                                       tokens[refresh].begin - afterName).trimmed() +
                            ' ' + raw.mid(tokens[as].begin).trimmed();
        if (result.definition.endsWith(';')) result.definition.chop(1);
        result.definition = result.definition.trimmed();
        result.refresh = refresh < 0 ? QString("IMMEDIATE") : QString::fromUtf8(
            raw.mid(tokens[refresh].end, tokens[as].begin - tokens[refresh].end)).trimmed();
    } else if (result.verb == "ALTER" && materialized) {
        if (word(suffixStart) != "SET" || !QStringList{"REFRESH","TTL","EXPIRE"}.contains(word(suffixStart+1)))
            fail("可修改物化视图的刷新策略、TTL 或过期设置");
    } else if (word(suffixStart) != "AS") {
        fail("QuestDB 普通视图需要 AS 查询");
    }
    return result;
}
}

QString questDbViewStatement(const CatalogNode& node, const QString& source, const SourceDefinition& before) {
    if (!isSourceRelation(node.kind)) fail("请选择 QuestDB 视图");
    const bool materialized = node.kind == "materializedView";
    const auto kind = materialized ? QString("MATERIALIZED VIEW ") : QString("VIEW ");
    const auto parsed = viewHeader(source,node,materialized);
    if (!before.exists && parsed.verb != "CREATE") fail("新视图需要使用 CREATE");
    if (before.exists && before.node.object != node.object) fail("请在保存视图时保留对象名称");
    const auto name = questDbName(node);
    if (!before.exists) return "CREATE " + kind + name + ' ' + QString::fromUtf8(parsed.suffix);
    if (!materialized || parsed.verb == "ALTER")
        return "ALTER " + kind + name + ' ' + QString::fromUtf8(parsed.suffix);
    if (parsed.verb != "CREATE") fail("物化视图不支持替换定义");
    const auto baseline = viewHeader(before.sql,node,true);
    if (parsed.definition != baseline.definition) fail("QuestDB 物化视图的查询或布局需用新视图迁移");
    if (parsed.refresh == baseline.refresh) fail("未修改物化视图刷新策略");
    return "ALTER " + kind + name + " SET REFRESH " + parsed.refresh;
}

SourceDefinition readQuestDbSource(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (!isSourceRelation(node.kind)) fail("请选择 QuestDB 视图");
    const auto result = read(db,questDbDefinitionSql(node),cancel,1);
    requireComplete(result);
    SourceDefinition definition;
    definition.node = node;
    definition.sql = result.rows.value(0).value(0).toString();
    if (definition.sql.isEmpty()) fail("QuestDB 未返回视图定义");
    definition.exists = true;
    return definition;
}

SourceDesignResult applyQuestDbSource(const ConnectionProfile& profile, const SourceDefinition& before,
                                     const CatalogNode& node, const QString& sql, bool remove,
                                     const Cancellation& cancel) {
    SourceDesignResult out;
    out.definition = before;
    try {
        if (profile.readOnly || profile.http.enabled) fail("此连接不能修改 QuestDB 视图");
        if (!isSourceRelation(node.kind) || (remove && !before.exists)) fail("请选择已有视图");
        const auto statement = remove ? QString("DROP ") +
            (node.kind == "view" ? "VIEW " : "MATERIALIZED VIEW ") + questDbName(node) :
            questDbViewStatement(node,sql,before);
        if (cancel->load()) { out.cancelled = true; return out; }
        auto target = profile;
        target.advanced.initialSql.clear();
        auto db = connectDatabase(target);
        if (before.exists && readQuestDbSource(*db,before.node,cancel).sql != before.sql)
            fail("QuestDB 视图定义已变化，请重新读取");
        read(*db,statement,cancel,1);
        out.applied = true;
        out.deleted = remove;
        if (!remove) {
            try { out.definition = readQuestDbSource(*db,node,cancel); }
            catch (const std::exception& error) { out.refreshError = QString::fromUtf8(error.what()); }
        } else out.definition.exists = false;
    } catch (const std::exception& error) {
        out.cancelled = cancel->load();
        if (!out.cancelled) out.error = QString::fromUtf8(error.what());
    }
    return out;
}


bool canInsertQuestDbRows(const ConnectionProfile& profile, const TableDefinition& table) {
    return profile.driver==K::QuestDb && !profile.readOnly && !profile.http.enabled &&
        table.node.kind=="table" && !table.node.key.isEmpty() && !table.columns.isEmpty() &&
        !table.node.tableProperties.value("questDbDedup").toBool();
}

bool canUpdateQuestDbRow(const ConnectionProfile& profile, const TableDefinition& table) {
    if (!canInsertQuestDbRows(profile,table) || table.rowFormat!="BYPASS WAL") return false;
    const QSet<QString> comparable{"BYTE","SHORT","INT","LONG","FLOAT","DOUBLE","BOOLEAN","DATE",
        "TIMESTAMP","TIMESTAMP_NS","STRING","SYMBOL","VARCHAR","CHAR","UUID","IPV4","DECIMAL"};
    return std::all_of(table.columns.cbegin(),table.columns.cend(),[&](const auto& field) {
        return comparable.contains(field.type.section('(',0,0).trimmed());
    });
}

namespace {
bool nullValue(const QVariant& value) { return !value.isValid() || value.isNull(); }

void updateRow(Database& db, const ConnectionProfile& profile, const TableDefinition& table,
               const DataRowChange& change, const Cancellation& cancel, DataCommitResult& out) {
    if (!canUpdateQuestDbRow(profile,table) || change.original.size()!=table.columns.size() ||
        change.values.size()!=table.columns.size() || !change.defaulted.isEmpty())
        fail("QuestDB 数据页只支持单行标量编辑，且需要普通非 WAL 表");
    QStringList updates, original;
    QVector<QVariant> args;
    for (const auto index:change.touched)
        if (index < 0 || index >= table.columns.size()) fail("QuestDB 字段已变化，请重新加载数据");
    for (int i=0; i<table.columns.size(); ++i) {
        if (!change.touched.contains(i) || change.values[i]==change.original[i]) continue;
        const auto& field = table.columns[i];
        if (questDbDesignated(field)) fail("QuestDB 指定时间戳不能直接修改");
        updates << identifier(field.name) + " = " + bindDataColumn(args,change.values[i],K::QuestDb,field);
    }
    if (updates.isEmpty()) return;
    for (int i=0; i<table.columns.size(); ++i) {
        const auto& field=table.columns[i];
        const auto& value=change.original[i];
        original << (nullValue(value) ? identifier(field.name)+" IS NULL" :
            identifier(field.name)+" = "+bindDataColumn(args,value,K::QuestDb,field));
    }
    bool validId = false;
    const auto id = table.node.key.toLongLong(&validId);
    if (!validId || id < 0) fail("QuestDB 未返回可核对的表标识");
    const auto target = questDbName(table.node);
    const auto predicates = original.join(" AND ");
    // Count under the same UPDATE statement so duplicates or a concurrent change
    // cannot expand a one-row edit into a multi-row update.
    const auto statement = "UPDATE " + target + " SET " + updates.join(", ") + " WHERE (" + predicates +
        ") AND (SELECT count() FROM " + target + " WHERE " + predicates +
        ") = 1 AND (SELECT id FROM tables() WHERE table_name = " + textLiteral(table.node.object) +
        ") = " + QString::number(id);
    QueryResult result;
    try { result=db.executeBound(statement,args,{1},cancel); }
    catch (...) { out.commitUnknown=true; throw; }
    if (result.cancelled || cancel->load() || result.executionUnknown) {
        out.commitUnknown = true;
        fail("QuestDB 修改结果待确认，请重新加载");
    }
    if (!result.error.isEmpty()) fail(result.error);
    if (result.affectedRows != 1) fail("原记录已变化或存在重复记录，未确认写入");
    out.updated=1;
}
}

DataCommitResult writeQuestDbRows(Database& db, const ConnectionProfile& profile, const TableDefinition& before,
                                  const QVector<DataRowChange>& changes, const Cancellation& cancel) {
    DataCommitResult out;
    bool transaction = false;
    bool commitAttempted = false;
    try {
        if (changes.isEmpty()) return out;
        if (changes.size() > 1000 || !canInsertQuestDbRows(profile,before))
            fail("QuestDB 此操作只向未启用去重的可写表新增记录");
        const auto table = readQuestDbTable(db,before.node,cancel,false);
        if (!canInsertQuestDbRows(profile,table) || table.node.key != before.node.key ||
            table.columns != before.columns || table.rowFormat != before.rowFormat)
            fail("QuestDB 表结构或写入策略已变化，请重新加载数据");
        if (changes.size()==1 && changes.front().state==DataRowState::Modified) {
            updateRow(db,profile,table,changes.front(),cancel,out);
            return out;
        }
        QVector<QPair<QString,QVector<QVariant>>> statements;
        for (const auto& change : changes) {
            if (change.state != DataRowState::Inserted || change.values.size() != table.columns.size())
                fail("QuestDB 数据页仅允许新增记录");
            QStringList fields, markers;
            QVector<QVariant> values;
            for (int i = 0; i < table.columns.size(); ++i) {
                const auto& field = table.columns.at(i);
                const auto& value = change.values.at(i);
                if (questDbDesignated(field) && (!value.isValid() || value.isNull() || value.toString().trimmed().isEmpty()))
                    fail("请填写指定时间戳字段 " + field.name);
                if ((!change.touched.contains(i) || change.defaulted.contains(i)) && !questDbDesignated(field)) continue;
                if (value.userType()==QMetaType::QByteArray || (value.isValid() && field.type=="BINARY"))
                    fail("QuestDB 的 PGWire 不支持写入二进制字段");
                fields << identifier(field.name);
                markers << bindDataColumn(values,value,K::QuestDb,field);
            }
            if (fields.isEmpty()) fail("请至少填写一个字段");
            statements << qMakePair("INSERT INTO " + questDbName(table.node) + " (" + fields.join(", ") +
                                    ") VALUES (" + markers.join(", ") + ')',std::move(values));
        }
        read(db,"BEGIN",cancel,1);
        transaction = true;
        if (db.transactionState()!=TransactionState::Active) fail("QuestDB 未开启插入事务");
        for (const auto& statement : statements) {
            const auto result = db.executeBound(statement.first,statement.second,{1},cancel);
            if (result.cancelled || cancel->load()) fail("操作已停止");
            if (!result.error.isEmpty()) fail(result.error);
        }
        commitAttempted = true;
        read(db,"COMMIT",cancel,1);
        transaction = false;
        out.inserted = statements.size();
    } catch (const std::exception& error) {
        out.cancelled = cancel->load();
        if (!out.cancelled) out.error = QString::fromUtf8(error.what());
        if (transaction) {
            try {
                const auto state = db.transactionState();
                if (state==TransactionState::Active || state==TransactionState::Failed) {
                    read(db,"ROLLBACK",cancellation(),1);
                    out.rolledBack = db.transactionState()==TransactionState::Idle;
                }
            } catch (const std::exception&) {
            }
            out.commitUnknown = commitAttempted && !out.rolledBack;
        }
    }
    return out;
}

}
