#include "table_design_internal.hpp"
#include "navidog/trigger_design.hpp"

namespace navidog::design {
QString firebirdFieldTypeSql() {
    return "CASE WHEN COALESCE(f.RDB$DIMENSIONS,0)>0 THEN 'ARRAY' "
           "WHEN f.RDB$FIELD_TYPE IN (7,8,16,26) AND f.RDB$FIELD_SUB_TYPE IN (1,2) "
           "AND f.RDB$FIELD_PRECISION IS NOT NULL THEN "
           "CASE WHEN f.RDB$FIELD_SUB_TYPE=1 THEN 'NUMERIC(' ELSE 'DECIMAL(' END || "
           "f.RDB$FIELD_PRECISION || ',' || (-f.RDB$FIELD_SCALE) || ')' "
           "WHEN f.RDB$FIELD_TYPE=7 THEN 'SMALLINT' WHEN f.RDB$FIELD_TYPE=8 THEN 'INTEGER' "
           "WHEN f.RDB$FIELD_TYPE=16 THEN 'BIGINT' WHEN f.RDB$FIELD_TYPE=26 THEN 'INT128' "
           "WHEN f.RDB$FIELD_TYPE=261 THEN 'BLOB SUB_TYPE ' || COALESCE(f.RDB$FIELD_SUB_TYPE,0) "
           "WHEN f.RDB$FIELD_TYPE=14 THEN 'CHAR(' || COALESCE(f.RDB$CHARACTER_LENGTH,f.RDB$FIELD_LENGTH) || ')' "
           "WHEN f.RDB$FIELD_TYPE=37 THEN 'VARCHAR(' || COALESCE(f.RDB$CHARACTER_LENGTH,f.RDB$FIELD_LENGTH) || ')' "
           "WHEN f.RDB$FIELD_TYPE=24 THEN 'DECFLOAT(16)' WHEN f.RDB$FIELD_TYPE=25 THEN 'DECFLOAT(34)' "
           "WHEN f.RDB$FIELD_TYPE=28 THEN 'TIME WITH TIME ZONE' "
           "WHEN f.RDB$FIELD_TYPE=29 THEN 'TIMESTAMP WITH TIME ZONE' "
           "WHEN f.RDB$FIELD_TYPE=27 THEN 'DOUBLE PRECISION' ELSE TRIM(t.RDB$TYPE_NAME) END";
}

namespace {
using O = TableObjectKind;

TableObject& catalogObject(TableDefinition& table, QHash<QString, int>& positions,
                           const QString& key, const QString& name, O kind) {
    auto position = positions.constFind(key);
    if (position != positions.cend()) return table.objects[*position];
    TableObject object;
    object.kind = kind;
    object.name = object.originalName = name;
    positions.insert(key, table.objects.size());
    table.objects << object;
    return table.objects.last();
}

void addTerm(TableObject& object, const QString& term) {
    if (!object.expression.isEmpty()) object.expression += ", ";
    object.expression += term;
}

QString db2Rule(const QString& code) {
    if (code == "C") return "CASCADE";
    if (code == "N") return "SET NULL";
    if (code == "R") return "RESTRICT";
    return "NO ACTION";
}

QString prefixedCheck(QString source) {
    static const QRegularExpression prefix(R"(^\s*CHECK\b\s*)", QRegularExpression::CaseInsensitiveOption);
    return source.remove(prefix).trimmed();
}

bool firebirdAtLeast(Database& db, int major) {
    static const QRegularExpression version(R"((?:V|^)([0-9]+)\.)");
    return version.match(db.serverVersion()).captured(1).toInt() >= major;
}
}

TableDefinition readFirebirdTable(Database& db, const CatalogNode& node,
                                  const Cancellation& cancel, bool details) {
    TableDefinition table;
    table.node = node;
    table.node.schema.clear();
    table.exists = true;
    const auto name = lit(node.object, K::Firebird);
    const auto relation = read(db, "SELECT RDB$DESCRIPTION, COALESCE(RDB$SYSTEM_FLAG,0), "
        "COALESCE(RDB$RELATION_TYPE,0) FROM RDB$RELATIONS WHERE RDB$RELATION_NAME=" + name, cancel);
    if (relation.rows.size() != 1) fail("未读取到 Firebird 表或视图");
    table.comment = relation.rows[0][0].toString();
    table.node.tableProperties["firebirdRelationType"] = relation.rows[0][2].toInt();
    if (node.kind != "view" && (relation.rows[0][1].toInt() != 0 || relation.rows[0][2].toInt() == 1))
        fail("请通过 SQL 查看 Firebird 系统表或视图的定义");
    const auto defaultCharset = read(db, "SELECT TRIM(RDB$CHARACTER_SET_NAME) FROM RDB$DATABASE",cancel)
        .rows.value(0).value(0).toString();
    const auto rows = read(db, "SELECT TRIM(TRAILING FROM r.RDB$FIELD_NAME), " +
        firebirdFieldTypeSql() + ", COALESCE(r.RDB$NULL_FLAG,f.RDB$NULL_FLAG,0), "
        "r.RDB$DEFAULT_SOURCE,r.RDB$DESCRIPTION,r.RDB$IDENTITY_TYPE,f.RDB$COMPUTED_SOURCE,"
        "COALESCE(f.RDB$SYSTEM_FLAG,0),TRIM(TRAILING FROM r.RDB$FIELD_SOURCE), "
        "r.RDB$COLLATION_ID,TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME) "
        "FROM RDB$RELATION_FIELDS r JOIN RDB$FIELDS f ON f.RDB$FIELD_NAME=r.RDB$FIELD_SOURCE "
        "LEFT JOIN RDB$TYPES t ON t.RDB$TYPE=f.RDB$FIELD_TYPE AND t.RDB$FIELD_NAME='RDB$FIELD_TYPE' "
        "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID=f.RDB$CHARACTER_SET_ID "
        "WHERE r.RDB$RELATION_NAME=" + name + " ORDER BY r.RDB$FIELD_POSITION", cancel);
    static const QRegularExpression defaultPrefix(R"(^\s*DEFAULT\b\s*)", QRegularExpression::CaseInsensitiveOption);
    for (const auto& row : rows.rows) {
        TableColumn column;
        column.name = column.originalName = row[0].toString();
        column.type = row[1].toString();
        column.nullable = row[2].toInt() == 0;
        column.defaultExpression = row[3].toString().remove(defaultPrefix).trimmed();
        column.comment = row[4].toString();
        column.autoIncrement = !row[5].isNull();
        if (column.autoIncrement) column.generation = row[5].toInt() == 0 ? "ALWAYS" : "BY DEFAULT";
        column.generatedExpression = row[6].toString();
        const auto domain = row[8].toString();
        // System-created implicit domains have RDB$ names and may have flag 0.
        if (row[7].toInt() == 0 && !QRegularExpression(R"(^RDB\$[0-9]+$)").match(domain).hasMatch()) {
            column.type = quoteIdentifier(domain, K::Firebird);
            column.protectedReason = "域字段请使用 SQL 修改，以保留域的属性";
        }
        if (column.type == "ARRAY" || column.autoIncrement || !column.generatedExpression.isEmpty() ||
            row[9].toInt() != 0 || (!row[10].isNull() && row[10].toString()!=defaultCharset))
            column.protectedReason = "此 Firebird 字段包含特殊属性，请使用 SQL 修改";
        if (column.type.isEmpty()) fail("无法读取 Firebird 字段类型");
        table.columns << column;
    }
    if (table.columns.isEmpty()) fail("未读取到 Firebird 表字段");

    if (node.kind != "view") {
        const auto keys = read(db, "SELECT TRIM(TRAILING FROM c.RDB$CONSTRAINT_NAME), "
            "TRIM(TRAILING FROM s.RDB$FIELD_NAME), s.RDB$FIELD_POSITION "
            "FROM RDB$RELATION_CONSTRAINTS c JOIN RDB$INDEX_SEGMENTS s ON s.RDB$INDEX_NAME=c.RDB$INDEX_NAME "
            "WHERE c.RDB$CONSTRAINT_TYPE='PRIMARY KEY' AND c.RDB$RELATION_NAME=" + name +
            " ORDER BY s.RDB$FIELD_POSITION", cancel);
        for (const auto& row : keys.rows) {
            table.primaryKeyName = row[0].toString();
            for (auto& column : table.columns) if (column.name == row[1].toString()) {
                column.primaryKey = row[2].toInt() + 1;
                column.nullable = false;
            }
        }
        if (details) readFirebirdTableDetails(db, table, cancel);
    }
    table.detailsLoaded = details && node.kind != "view";
    return table;
}

void readFirebirdTableDetails(Database& db, TableDefinition& table, const Cancellation& cancel) {
    const auto name = lit(table.node.object, K::Firebird);
    const auto where = " WHERE c.RDB$RELATION_NAME=" + name;
    QHash<QString, int> positions;
    auto rows = read(db, "SELECT TRIM(TRAILING FROM c.RDB$CONSTRAINT_NAME), "
        "TRIM(TRAILING FROM s.RDB$FIELD_NAME), COALESCE(i.RDB$INDEX_TYPE,0) "
        "FROM RDB$RELATION_CONSTRAINTS c JOIN RDB$INDICES i ON i.RDB$INDEX_NAME=c.RDB$INDEX_NAME "
        "JOIN RDB$INDEX_SEGMENTS s ON s.RDB$INDEX_NAME=c.RDB$INDEX_NAME" + where +
        " AND c.RDB$CONSTRAINT_TYPE='UNIQUE' ORDER BY 1,s.RDB$FIELD_POSITION", cancel);
    for (const auto& row : rows.rows) {
        const auto name = row[0].toString();
        auto& object = catalogObject(table, positions, "U:" + name, name, O::Index);
        object.unique = object.constraint = true;
        object.columns << row[1].toString();
        addTerm(object, quoteIdentifier(row[1].toString(), K::Firebird));
        if (row[2].toInt() != 0) object.protectedReason = "请通过 SQL 修改使用降序索引的唯一约束";
    }
    rows = read(db, "SELECT TRIM(TRAILING FROM c.RDB$CONSTRAINT_NAME), "
        "TRIM(TRAILING FROM local_key.RDB$FIELD_NAME), TRIM(TRAILING FROM target.RDB$RELATION_NAME), "
        "TRIM(TRAILING FROM target_key.RDB$FIELD_NAME), TRIM(f.RDB$DELETE_RULE), TRIM(f.RDB$UPDATE_RULE) "
        "FROM RDB$RELATION_CONSTRAINTS c "
        "JOIN RDB$REF_CONSTRAINTS f ON f.RDB$CONSTRAINT_NAME=c.RDB$CONSTRAINT_NAME "
        "JOIN RDB$RELATION_CONSTRAINTS target ON target.RDB$CONSTRAINT_NAME=f.RDB$CONST_NAME_UQ "
        "JOIN RDB$INDEX_SEGMENTS local_key ON local_key.RDB$INDEX_NAME=c.RDB$INDEX_NAME "
        "JOIN RDB$INDEX_SEGMENTS target_key ON target_key.RDB$INDEX_NAME=target.RDB$INDEX_NAME "
        "AND target_key.RDB$FIELD_POSITION=local_key.RDB$FIELD_POSITION" + where +
        " ORDER BY 1,local_key.RDB$FIELD_POSITION", cancel);
    for (const auto& row : rows.rows) {
        const auto name = row[0].toString();
        auto& object = catalogObject(table, positions, "F:" + name, name, O::ForeignKey);
        object.columns << row[1].toString();
        object.referenceTable = row[2].toString();
        object.referenceColumns << row[3].toString();
        object.onDelete = row[4].toString();
        object.onUpdate = row[5].toString();
    }
    rows = read(db, "SELECT TRIM(TRAILING FROM c.RDB$CONSTRAINT_NAME), t.RDB$TRIGGER_SOURCE "
        "FROM RDB$RELATION_CONSTRAINTS c LEFT JOIN RDB$CHECK_CONSTRAINTS x ON x.RDB$CONSTRAINT_NAME=c.RDB$CONSTRAINT_NAME "
        "LEFT JOIN RDB$TRIGGERS t ON t.RDB$TRIGGER_NAME=x.RDB$TRIGGER_NAME" + where +
        " AND c.RDB$CONSTRAINT_TYPE='CHECK' ORDER BY 1,t.RDB$TRIGGER_NAME", cancel);
    for (const auto& row : rows.rows) {
        const auto name = row[0].toString();
        auto& object = catalogObject(table, positions, "C:" + name, name, O::Check);
        if (!row[1].toString().isEmpty()) object.expression = prefixedCheck(row[1].toString());
    }
    for (auto& object : table.objects)
        if (object.kind == O::Check && object.expression.isEmpty())
            object.protectedReason = "检查约束表达式不可见，请使用 SQL 修改";

    const auto condition = firebirdAtLeast(db, 5) ? QString("i.RDB$CONDITION_SOURCE") : QString("NULL");
    rows = read(db, "SELECT TRIM(TRAILING FROM i.RDB$INDEX_NAME), COALESCE(i.RDB$UNIQUE_FLAG,0), "
        "COALESCE(i.RDB$INDEX_TYPE,0), COALESCE(i.RDB$INDEX_INACTIVE,0), "
        "i.RDB$EXPRESSION_SOURCE, TRIM(TRAILING FROM s.RDB$FIELD_NAME), i.RDB$DESCRIPTION, " + condition +
        " FROM RDB$INDICES i LEFT JOIN RDB$INDEX_SEGMENTS s ON s.RDB$INDEX_NAME=i.RDB$INDEX_NAME "
        "WHERE i.RDB$RELATION_NAME=" + name + " AND COALESCE(i.RDB$SYSTEM_FLAG,0)=0 "
        "AND NOT EXISTS(SELECT 1 FROM RDB$RELATION_CONSTRAINTS c WHERE c.RDB$INDEX_NAME=i.RDB$INDEX_NAME) "
        "ORDER BY 1,s.RDB$FIELD_POSITION", cancel);
    static const QRegularExpression wherePrefix(R"(^\s*WHERE\b\s*)", QRegularExpression::CaseInsensitiveOption);
    for (const auto& row : rows.rows) {
        const auto name = row[0].toString();
        auto& object = catalogObject(table, positions, "I:" + name, name, O::Index);
        object.unique = row[1].toInt() != 0;
        object.method = row[2].toInt() ? "DESCENDING" : "ASCENDING";
        object.enabled = row[3].toInt() == 0;
        object.comment = row[6].toString();
        object.predicate = row[7].toString().remove(wherePrefix).trimmed();
        if (!row[4].toString().isEmpty()) {
            const auto source = row[4].toString().trimmed();
            object.sql = QString("CREATE ") + (object.unique ? "UNIQUE " : "") + object.method +
                " INDEX " + quoteIdentifier(name, K::Firebird) + " ON " +
                quoteIdentifier(table.node.object, K::Firebird) + " COMPUTED BY (" + source + ")" +
                (object.predicate.isEmpty() ? QString{} : " WHERE " + object.predicate);
            object.expression = source;
        } else if (!row[5].isNull()) {
            addTerm(object, quoteIdentifier(row[5].toString(), K::Firebird));
        }
        if (object.expression.isEmpty()) object.protectedReason = "索引表达式不可见，请使用 SQL 修改";
    }
    rows = read(db, "SELECT TRIM(TRAILING FROM RDB$TRIGGER_NAME), COALESCE(RDB$TRIGGER_INACTIVE,0), "
        "RDB$TRIGGER_SOURCE FROM RDB$TRIGGERS WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 "
        "AND RDB$RELATION_NAME=" + name + " ORDER BY 1", cancel);
    ConnectionProfile profile;
    profile.driver = K::Firebird;
    for (const auto& row : rows.rows) {
        TableObject object;
        object.kind = O::Trigger;
        object.name = object.originalName = row[0].toString();
        object.enabled = row[1].toInt() == 0;
        auto trigger = table.node;
        trigger.kind = "trigger";
        trigger.object = object.name;
        // The dedicated editor reconstructs timing, events, and SQL SECURITY.
        try {
            object.sql = readTriggerDefinition(db, profile, trigger, cancel).sql;
        } catch (const std::runtime_error&) {
            if (cancel->load()) throw;
            object.sql = row[2].toString();
            object.protectedReason = "完整触发器定义不可见，请在触发器编辑器中查看";
        }
        table.objects << object;
    }
}

void readDb2TableDetails(Database& db, TableDefinition& table, const Cancellation& cancel) {
    const auto schema = lit(table.node.schema, K::Db2);
    const auto name = lit(table.node.object, K::Db2);
    const auto where = " WHERE TABSCHEMA=" + schema + " AND TABNAME=" + name;
    const auto properties = read(db, "SELECT REMARKS,TBSPACE,TABLEORG,TYPE,TEMPORALTYPE,COMPRESSION,"
        "INDEX_TBSPACE,LONG_TBSPACE,ACCESS_MODE FROM SYSCAT.TABLES" + where, cancel);
    if (properties.rows.size() != 1) fail("未读取到 Db2 表属性");
    table.comment = properties.rows[0][0].toString();
    table.tablespace = properties.rows[0][1].toString();
    const auto& storage = properties.rows.front();
    table.node.tableProperties["db2PartitionedTable"] = storage.value(3).toString()=="T" && table.tablespace.isEmpty();
    const auto compression = storage.value(5).toString().trimmed();
    table.node.tableProperties["db2SpecialTable"] = storage.value(2).toString() != "R" ||
        storage.value(3).toString() != "T" || storage.value(4).toString() != "N" || table.tablespace.isEmpty() ||
        (!compression.isEmpty() && compression!="N") || !storage.value(6).toString().isEmpty() ||
        !storage.value(7).toString().isEmpty() || !storage.value(8).toString().trimmed().isEmpty();
    QHash<QString, int> positions;
    auto rows = read(db, "SELECT c.CONSTNAME,c.TYPE,c.ENFORCED,k.COLNAME "
        "FROM SYSCAT.TABCONST c JOIN SYSCAT.KEYCOLUSE k ON k.TABSCHEMA=c.TABSCHEMA AND "
        "k.TABNAME=c.TABNAME AND k.CONSTNAME=c.CONSTNAME WHERE c.TABSCHEMA=" + schema +
        " AND c.TABNAME=" + name + " AND c.TYPE IN ('P','U') ORDER BY c.CONSTNAME,k.COLSEQ", cancel);
    for (const auto& row : rows.rows) {
        const auto name = row[0].toString();
        if (row[1].toString() == "P") {
            table.primaryKeyName = name;
            continue;
        }
        auto& object = catalogObject(table, positions, "U:" + name, name, O::Index);
        object.constraint = object.unique = true;
        object.columns << row[3].toString();
        addTerm(object, quoteIdentifier(row[3].toString(), K::Db2));
        if (row[2].toString() != "Y") object.protectedReason = "请通过 SQL 修改未强制执行的约束";
    }
    rows = read(db, "SELECT r.CONSTNAME,k.COLNAME,r.REFTABSCHEMA,r.REFTABNAME,p.COLNAME,"
        "r.DELETERULE,r.UPDATERULE,c.ENFORCED FROM SYSCAT.REFERENCES r "
        "JOIN SYSCAT.TABCONST c ON c.TABSCHEMA=r.TABSCHEMA AND c.TABNAME=r.TABNAME AND c.CONSTNAME=r.CONSTNAME "
        "JOIN SYSCAT.KEYCOLUSE k ON k.TABSCHEMA=r.TABSCHEMA AND k.TABNAME=r.TABNAME AND k.CONSTNAME=r.CONSTNAME "
        "JOIN SYSCAT.KEYCOLUSE p ON p.TABSCHEMA=r.REFTABSCHEMA AND p.TABNAME=r.REFTABNAME "
        "AND p.CONSTNAME=r.REFKEYNAME AND p.COLSEQ=k.COLSEQ WHERE r.TABSCHEMA=" + schema +
        " AND r.TABNAME=" + name + " ORDER BY r.CONSTNAME,k.COLSEQ", cancel);
    for (const auto& row : rows.rows) {
        const auto name = row[0].toString();
        auto& object = catalogObject(table, positions, "F:" + name, name, O::ForeignKey);
        object.columns << row[1].toString();
        object.referenceSchema = row[2].toString();
        object.referenceTable = row[3].toString();
        object.referenceColumns << row[4].toString();
        object.onDelete = db2Rule(row[5].toString());
        object.onUpdate = db2Rule(row[6].toString());
        object.enabled = row[7].toString() == "Y";
        if (!object.enabled) object.protectedReason = "请通过 SQL 修改未强制执行的约束";
    }
    rows = read(db, "SELECT x.CONSTNAME,x.TEXT,c.ENFORCED FROM SYSCAT.CHECKS x "
        "JOIN SYSCAT.TABCONST c ON c.TABSCHEMA=x.TABSCHEMA AND c.TABNAME=x.TABNAME AND c.CONSTNAME=x.CONSTNAME "
        "WHERE x.TABSCHEMA=" + schema + " AND x.TABNAME=" + name + " AND c.TYPE='K' ORDER BY x.CONSTNAME", cancel);
    for (const auto& row : rows.rows) {
        auto& object = catalogObject(table, positions, "C:" + row[0].toString(), row[0].toString(), O::Check);
        object.expression = row[1].toString().trimmed();
        object.enabled = row[2].toString() == "Y";
        if (!object.enabled || object.expression.isEmpty())
            object.protectedReason = "请通过 SQL 修改未强制执行或源文本不可见的约束";
    }

    rows = read(db, "SELECT i.INDSCHEMA,i.INDNAME,i.UNIQUERULE,i.INDEXTYPE,i.SYSTEM_REQUIRED,"
        "c.COLNAME,c.COLORDER,c.TEXT,i.REMARKS "
        "FROM SYSCAT.INDEXES i LEFT JOIN SYSCAT.INDEXCOLUSE c ON c.INDSCHEMA=i.INDSCHEMA AND c.INDNAME=i.INDNAME "
        "WHERE i.TABSCHEMA=" + schema + " AND i.TABNAME=" + name +
        " ORDER BY i.INDSCHEMA,i.INDNAME,c.COLSEQ", cancel);
    for (const auto& row : rows.rows) {
        const auto owner = row[0].toString();
        const auto name = row[1].toString();
        if (row[2].toString() == "P" || row[4].toInt() == 1) continue;
        auto& object = catalogObject(table, positions, "I:" + owner + ":" + name,
                                     owner==table.node.schema ? name : owner+"."+name, O::Index);
        object.unique = row[2].toString() == "U";
        object.comment = row[8].toString();
        object.tablespaceMovable = false;
        const auto order = row[6].toString();
        if (owner != table.node.schema || row[4].toInt() != 0 ||
            row[3].toString().trimmed() != "REG" || (order != "A" && order != "D") ||
            row[5].isNull() || !row[7].toString().isEmpty())
            object.protectedReason = "请通过 SQL 修改特殊或跨 Schema 的 Db2 索引";
        if (!row[5].isNull())
            addTerm(object, quoteIdentifier(row[5].toString(), K::Db2) + (order == "D" ? " DESC" : ""));
    }
}
}
