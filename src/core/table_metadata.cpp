#include "quesail/kwdb.hpp"
#include "table_design_internal.hpp"
#include "derby_objects.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/database_sql.hpp"
#include <QMap>
#include <QSet>
#include <QVersionNumber>
#include <algorithm>
namespace quesail {
using namespace design;
namespace {
QString tiDbPredicateInDefinitionMode(const QString &predicate, QString &protectedReason) {
    if (!predicate.contains('\\')) return predicate;
    namespace sc = sql::compiler;
    const QByteArray prefix = "CREATE INDEX ix ON t (k) WHERE ";
    auto source = prefix + predicate.toUtf8();
    const auto parsed = sc::compile(sc::Dialect::TiDB, source.toStdString());
    if (parsed->ok() && parsed->model.roots.size() == 1) {
        for (auto it = parsed->tokens.rbegin(); it != parsed->tokens.rend(); ++it) {
            if (it->kind != sc::TokenKind::String) continue;
            const auto value = QString::fromStdString(it->value);
            if (value.contains(QChar::Null)) {
                protectedReason = "索引条件包含需保留的转义，请使用完整 SQL 修改。";
                return predicate;
            }
            source.replace(static_cast<int>(it->range.begin), static_cast<int>(it->range.end - it->range.begin),
                           ddlLiteral(value, K::TiDB).toUtf8());
        }
        return QString::fromUtf8(source.mid(prefix.size()));
    }
    protectedReason = "索引条件包含需保留的转义，请使用完整 SQL 修改。";
    return predicate;
}
void readTiDbIndexOptions(Database &db, TableDefinition &definition,
                          const QMap<QString, int> &indexes, const Cancellation &cancel) {
    if (indexes.isEmpty()) return;
    const auto capabilities = read(db, "SELECT UPPER(column_name) FROM information_schema.columns "
        "WHERE table_schema='information_schema' AND table_name='TIDB_INDEXES' "
        "AND UPPER(column_name) IN ('PREDICATE','IS_VISIBLE','IS_GLOBAL')", cancel);
    QSet<QString> fields;
    for (const auto &row : capabilities.rows) fields.insert(row.value(0).toString());
    const QString predicate = fields.contains("PREDICATE") ? "predicate" : "NULL";
    const QString visibility = fields.contains("IS_VISIBLE") ? "is_visible" : "NULL";
    const QString global = fields.contains("IS_GLOBAL") ? "is_global" : "NULL";
    const auto metadata = read(db, "SELECT key_name," + predicate + "," + visibility + "," + global +
        " FROM information_schema.tidb_indexes WHERE seq_in_index=1 AND table_schema=" +
        lit(definition.node.database, K::TiDB) + " AND table_name=" + lit(definition.node.object, K::TiDB), cancel);
    const auto actual = compilerDistributedMySqlVersion(K::TiDB, DatabaseVersion::Auto,
                                                       DatabaseVersion::Unknown, db.serverVersion());
    const bool predicateUnknown = (!actual || actual->couldMeet(8, 5, 7)) && !fields.contains("PREDICATE");
    QSet<QString> seen;
    for (const auto &row : metadata.rows) {
        const auto name = row.value(0).toString();
        const auto position = indexes.constFind(name);
        if (position == indexes.cend()) continue;
        seen.insert(name);
        auto &index = definition.objects[*position];
        index.predicate = tiDbPredicateInDefinitionMode(row.value(1).toString(), index.protectedReason);
        const auto visible = row.value(2).toString();
        index.enabled = visible != "NO";
        if (row.value(3).toBool())
            index.protectedReason = "全局索引请使用完整 SQL 修改。";
        else if (predicateUnknown || (visible != "YES" && visible != "NO"))
            index.protectedReason = "目录未提供完整的索引条件或可见性，请使用 SQL 修改。";
    }
    for (auto i = indexes.cbegin(); i != indexes.cend(); ++i)
        if (!seen.contains(i.key()))
            definition.objects[i.value()].protectedReason = "索引目录结果不完整，请使用 SQL 修改。";
}
QString paren(const QString& source,int ordinal=0,K kind=K::SQLite){auto ts=tokens(source,kind);int depth=0,start=-1;for(const auto& t:ts){if(t.kind!=sql::TokenKind::Symbol)continue;if(t.text=="("){if(depth++==0){if(ordinal--==0)start=t.end;}}else if(t.text==")" && --depth==0 && start>=0)return slice(source,start,t.begin);}return {};}
QStringList commaParts(const QString& source,K driver=K::SQLite){auto ts=tokens(source,driver);int depth=0,start=0;QStringList out;for(const auto& t:ts){if(t.kind!=sql::TokenKind::Symbol)continue;if(t.text=="(")++depth;else if(t.text==")")--depth;else if(t.text=="," && depth==0){out<<slice(source,start,t.begin).trimmed();start=t.end;}}out<<slice(source,start,source.toUtf8().size()).trimmed();return out;}
void parseIndex(TableObject& o,const QString& ddl,K k){o.sql=ddl;auto ts=tokens(ddl,k);int on=-1,start=-1,end=-1,depth=0;for(int i=0;i<ts.size();++i){auto t=ts[i];if(t.kind==sql::TokenKind::Word && t.text.compare("ON",Qt::CaseInsensitive)==0 && on<0)on=i;if(on<0)continue;if(t.kind==sql::TokenKind::Word && t.text.compare("USING",Qt::CaseInsensitive)==0 && i+1<ts.size())o.method=ts[i+1].text;if(t.kind==sql::TokenKind::Symbol){if(t.text=="("){if(depth++==0 && start<0)start=t.end;}else if(t.text==")" && --depth==0 && start>=0){end=t.begin;auto tail=slice(ddl,t.end,ddl.toUtf8().size()).trimmed();if(tail.endsWith(';'))tail.chop(1);
            if (supportsIndexTablespace(k) && k != K::Oracle && tail.startsWith("TABLESPACE ", Qt::CaseInsensitive)) {
                const auto storage = tokens(tail, k);
                if (storage.size() >= 2 && unquote(storage[1].text) == o.tablespace)
                    tail = slice(tail, storage[1].end, tail.toUtf8().size()).trimmed();
            }
            if (usesGaussCatalog(k)) {
                static const QRegularExpression defaultStorage("^(?:TABLESPACE\\s+(?:pg_default|\"pg_default\"))(?:\\s+|$)",
                                                               QRegularExpression::CaseInsensitiveOption);
                tail.remove(defaultStorage);
            }
            if(tail.startsWith("WHERE ",Qt::CaseInsensitive))o.predicate=tail.mid(6).trimmed();else if(!tail.isEmpty())return;break;}}}if(start>=0 && end>=start){o.expression=slice(ddl,start,end);o.sql.clear();}}
void readPolarDbXDistributedIndexes(const QString& ddl, TableDefinition& definition) {
    const auto body = paren(ddl, 0, K::PolarDbX);
    if (body.isEmpty()) fail("无法读取 PolarDB-X 表的原始索引定义。");
    const QSet<QString> modifiers{"UNIQUE", "GLOBAL", "CLUSTERED", "COLUMNAR"};
    for (const auto& clause : commaParts(body, K::PolarDbX)) {
        const auto parts = tokens(clause, K::PolarDbX);
        QSet<QString> options;
        int i = 0;
        while (i < parts.size() && parts[i].kind == sql::TokenKind::Word &&
               modifiers.contains(parts[i].text.toUpper())) {
            options.insert(parts[i].text.toUpper());
            ++i;
        }
        if (i + 1 >= parts.size() || parts[i].kind != sql::TokenKind::Word ||
            (parts[i].text.compare("INDEX", Qt::CaseInsensitive) && parts[i].text.compare("KEY", Qt::CaseInsensitive)) ||
            !(options.contains("GLOBAL") || options.contains("CLUSTERED") || options.contains("COLUMNAR")))
            continue;
        const auto indexName = unquote(parts[i + 1].text);
        auto existing = std::find_if(definition.objects.begin(), definition.objects.end(), [&](const TableObject& index) {
            return index.name.compare(indexName, Qt::CaseInsensitive) == 0;
        });
        TableObject index;
        if (existing != definition.objects.end()) index = *existing;
        index.originalName = index.name = indexName;
        index.unique = options.contains("UNIQUE");
        index.method = options.contains("COLUMNAR") ? "CLUSTERED COLUMNAR" :
            options.contains("CLUSTERED") ? "CLUSTERED" : "GLOBAL";
        index.expression = paren(clause, 0, K::PolarDbX);
        index.sql = clause;
        index.protectedReason = "分布式索引请使用完整 SQL 修改，以保留覆盖列和分区选项。";
        if (existing == definition.objects.end()) definition.objects.append(index);
        else *existing = index;
    }
}
void readMySqlFamilyChecks(const QString& ddl, K driver, TableDefinition& definition) {
    const auto body = paren(ddl,0,driver);
    if (body.isEmpty()) fail("无法读取表的检查约束。");
    static const QRegularExpression disabled(
        R"(^(?:/\*!\d+\s+)?NOT\s+ENFORCED(?:\s*\*/)?\s*$)",
        QRegularExpression::CaseInsensitiveOption);
    for (const auto& part : commaParts(body,driver)) {
        const auto fields = tokens(part,driver);
        if (fields.size() < 5 || fields[0].text.compare("CONSTRAINT",Qt::CaseInsensitive) != 0 ||
            fields[2].text.compare("CHECK",Qt::CaseInsensitive) != 0)
            continue;
        TableObject check;
        check.kind = TableObjectKind::Check;
        check.originalName = check.name = unquote(fields[1].text);
        const auto expression = paren(part,0,driver);
        if (check.name.isEmpty() || expression.isEmpty()) fail("服务器返回了不完整的检查约束。");
        check.expression = mysqlMetadataExpression(expression,check.protectedReason);
        check.enabled = !disabled.match(part.mid(part.lastIndexOf(')')+1).trimmed()).hasMatch();
        definition.objects << check;
    }
}
void foreignRule(TableObject& o,const QString& clause,K kind=K::SQLite){auto ts=tokens(clause,kind);for(int i=0;i<ts.size();++i){auto t=ts[i].text.toUpper();if(t=="REFERENCES" && i+1<ts.size()){int j=i+1;auto first=unquote(ts[j++].text);o.referenceTable=first;while(j+1<ts.size() && ts[j].text=="."){o.referenceSchema=o.referenceTable;o.referenceTable=unquote(ts[j+1].text);j+=2;}if(j<ts.size() && ts[j].text=="("){int start=ts[j].end;while(j<ts.size() && ts[j].text!=")")++j;if(j<ts.size())o.referenceColumns=parseIdentifierList(slice(clause,start,ts[j].begin));}}
        if(t=="ON" && i+2<ts.size()){auto which=ts[i+1].text.toUpper(),rule=ts[i+2].text.toUpper();if((rule=="SET" || rule=="NO") && i+3<ts.size())rule+=" "+ts[i+3].text.toUpper();if(which=="DELETE")o.onDelete=rule;if(which=="UPDATE")o.onUpdate=rule;}
        if(t=="DEFERRABLE" && (i==0 || ts[i-1].text.compare("NOT",Qt::CaseInsensitive)!=0))o.deferrable=true;if(t=="INITIALLY" && i+1<ts.size())o.initiallyDeferred=ts[i+1].text.compare("DEFERRED",Qt::CaseInsensitive)==0;
    }}
void damengDetails(Database& db, TableDefinition& d, const Cancellation& cancel) {
    constexpr auto driver = K::Dameng;
    using Kind = TableObjectKind;
    const auto query = [&](const QString& sql) { return read(db, sql, cancel).rows; };
    const auto owner = lit(d.node.schema, driver);
    const auto table = lit(d.node.object, driver);
    const auto filter = " WHERE OWNER=" + owner + " AND TABLE_NAME=" + table;
    const auto ddl = [&](const QString& type, const QString& object) {
        const auto result = query("SELECT SYS.DBMS_METADATA.GET_DDL(" + lit(type, driver) + "," +
                                  lit(object, driver) + "," + owner + ") FROM SYS.SYSDUAL");
        if (result.isEmpty() || result.front().front().toString().trimmed().isEmpty())
            fail("无法读取达梦对象定义：" + object);
        return result.front().front().toString().trimmed();
    };
    d.rawSql = ddl("TABLE", d.node.object);
    const auto storage = query("SELECT TABLESPACE_NAME,PARTITIONED FROM SYS.ALL_TABLES" + filter);
    if (storage.size() == 1) {
        d.tablespace = storage.front().value(0).toString();
        d.node.tableProperties["partitionedTable"] = storage.front().value(1).toString() == "YES";
    }
    for (const auto& row : query("SELECT COMMENTS FROM SYS.ALL_TAB_COMMENTS" + filter))
        d.comment = row[0].toString();
    QMap<QString, QString> comments;
    try {
        // ALL_COL_COMMENTS.OWNER can be the user owning the schema rather than the schema name.
        for (const auto& row : query("SELECT COLNAME,COMMENT$ FROM SYS.VSYSCOLUMNCOMMENTS "
                                     "WHERE SCHNAME=" + owner + " AND TVNAME=" + table))
            comments.insert(row[0].toString(), row[1].toString());
    } catch (const std::runtime_error&) {
        if (cancel->load()) throw;
        // JDBC metadata already carries the remarks available to this connection.
    }
    for (auto& column : d.columns)
        column.comment = comments.value(column.name, column.comment);

    QMap<QString, QStringList> columns;
    for (const auto& row : query("SELECT CONSTRAINT_NAME,COLUMN_NAME FROM SYS.ALL_CONS_COLUMNS" + filter +
                                 " ORDER BY CONSTRAINT_NAME,POSITION"))
        columns[row[0].toString()] << row[1].toString();
    const auto constraints = query("SELECT c.CONSTRAINT_NAME,c.CONSTRAINT_TYPE,c.SEARCH_CONDITION,c.STATUS,"
                                   "c.R_OWNER,c.R_CONSTRAINT_NAME,r.TABLE_NAME,c.DELETE_RULE "
                                   "FROM SYS.ALL_CONSTRAINTS c LEFT JOIN SYS.ALL_CONSTRAINTS r "
                                   "ON r.OWNER=c.R_OWNER AND r.CONSTRAINT_NAME=c.R_CONSTRAINT_NAME "
                                   "WHERE c.OWNER=" + owner + " AND c.TABLE_NAME=" + table +
                                   " ORDER BY c.CONSTRAINT_NAME");
    for (const auto& row : constraints) {
        const auto type = row[1].toString();
        if (type == "P") continue;
        TableObject object;
        object.originalName = object.name = row[0].toString();
        object.enabled = row[3].toString() == "ENABLED";
        object.columns = columns.value(object.name);
        if (type == "C") {
            object.kind = Kind::Check;
            object.expression = row[2].toString();
            if (object.expression.isEmpty())
                object.protectedReason = "检查表达式不可见，请使用 SQL 编辑。";
        } else if (type == "U") {
            object.kind = Kind::Index;
            object.unique = object.constraint = true;
            object.expression = formatIdentifierList(object.columns, driver);
            if (object.columns.isEmpty())
                object.protectedReason = "唯一约束的字段不可见，请使用 SQL 编辑。";
        } else if (type == "R") {
            object.kind = Kind::ForeignKey;
            // ALL_CONSTRAINTS exposes DELETE_RULE, but not ON UPDATE in DM8.
            const auto clause = ddl("CONSTRAINT", object.name);
            foreignRule(object, clause);
            object.referenceSchema = row[4].toString();
            object.referenceTable = row[6].toString();
            if (object.referenceTable.isEmpty() || object.columns.isEmpty() ||
                object.columns.size() != object.referenceColumns.size())
                object.protectedReason = "外键引用信息不可见，请使用 SQL 编辑。";
        } else {
            continue;
        }
        d.objects << object;
    }

    const auto indexes = query("SELECT i.INDEX_NAME,i.UNIQUENESS,i.INDEX_TYPE,i.OWNER,i.PARTITIONED,i.VISIBILITY "
                               "FROM SYS.ALL_INDEXES i WHERE i.TABLE_OWNER=" + owner + " AND i.TABLE_NAME=" + table +
                               " AND i.GENERATED='N' AND NOT EXISTS (SELECT 1 FROM SYS.ALL_CONSTRAINTS c "
                               "WHERE c.INDEX_OWNER=i.OWNER AND c.INDEX_NAME=i.INDEX_NAME AND c.CONSTRAINT_TYPE IN ('P','U')) "
                               "ORDER BY i.INDEX_NAME");
    static const QRegularExpression defaultStorage(R"(\s+STORAGE\s*\(ON\s+"MAIN"\s*,\s*CLUSTERBTR\s*\)\s*;?$)",
                                                   QRegularExpression::CaseInsensitiveOption);
    for (const auto& row : indexes) {
        TableObject object;
        object.kind = Kind::Index;
        object.originalName = object.name = row[0].toString();
        object.unique = row[1].toString() == "UNIQUE";
        object.method = row[2].toString();
        object.enabled = row[5].toString() != "INVISIBLE";
        if (row[3].toString() == d.node.schema) {
            auto definition = ddl("INDEX", object.name);
            const auto storage = defaultStorage.match(definition);
            if (storage.hasMatch()) definition.truncate(storage.capturedStart());
            parseIndex(object, definition, driver);
        }
        if (object.expression.isEmpty() || !object.enabled || row[4].toString() == "YES" ||
            (object.method != "NORMAL" && object.method != "FUNCTION-BASED NORMAL"))
            object.protectedReason = "此索引包含高级属性，请通过 SQL 修改。";
        d.objects << object;
    }

    for (const auto& row : query("SELECT TRIGGER_NAME,STATUS,TRIGGER_BODY,OWNER FROM SYS.ALL_TRIGGERS "
                                 "WHERE TABLE_OWNER=" + owner + " AND TABLE_NAME=" + table + " ORDER BY TRIGGER_NAME")) {
        TableObject object;
        object.kind = Kind::Trigger;
        object.originalName = object.name = row[0].toString();
        object.enabled = row[1].toString() == "Y";
        object.sql = row[2].toString().trimmed();
        if (row[3].toString() != d.node.schema || object.sql.isEmpty())
            object.protectedReason = "触发器定义不可见或属于其他 Schema，请使用 SQL 编辑。";
        d.objects << object;
    }

    QueryResult fullText;
    try {
        fullText = db.execute("SELECT o.NAME,CONTEXT_INDEX_DEF(o.ID,1) FROM SYS.VSYSOBJECTS o "
                              "JOIN SYS.ALL_OBJECTS t ON t.OBJECT_ID=o.PID WHERE t.OWNER=" + owner +
                              " AND t.OBJECT_NAME=" + table +
                              " AND t.OBJECT_TYPE='TABLE' AND o.TYPE$='TABOBJ' AND o.SUBTYPE$='CNTIND' ORDER BY o.NAME",
                              {.maxRows=512, .maxBytes=8 * 1024 * 1024, .maxCellBytes=256 * 1024}, cancel);
    } catch (const std::runtime_error&) {
        if (cancel->load()) throw;
        // Accounts without access to the system dictionary can still use the regular catalog.
        return;
    }
    if (fullText.cancelled || cancel->load()) fail("读取已停止");
    if (fullText.truncated || fullText.cellTruncated) fail("全文索引目录超过读取上限");
    if (!fullText.error.isEmpty()) return;
    for (const auto& row : fullText.rows) {
        TableObject object;
        object.kind = Kind::Index;
        object.name = object.originalName = row[0].toString();
        object.method = "FULLTEXT";
        object.sql = row[1].toString().trimmed();
        if (object.sql.isEmpty())
            object.protectedReason = "全文索引定义不可见，请通过 SQL 修改。";
        d.objects << object;
    }
}
void h2AndHsqlDetails(Database& db, K kind, TableDefinition& d, const Cancellation& cancel) {
    using Kind = TableObjectKind;
    const auto query = [&](const QString& sql) { return read(db, sql, cancel).rows; };
    const bool hsql = kind==K::HsqlDb;
    const QString scope = "TABLE_SCHEMA=" + lit(d.node.schema, kind) + " AND ";
    const auto table = "TABLE_NAME=" + lit(d.node.object, kind);
    const auto filter = " WHERE " + scope + table;
    if (hsql) {
        const auto catalog = query("SELECT REMARKS,HSQLDB_TYPE,READ_ONLY FROM INFORMATION_SCHEMA.SYSTEM_TABLES "
            "WHERE TABLE_SCHEM="+lit(d.node.schema,kind)+" AND "+table);
        if (catalog.size()!=1) fail("未能读取唯一的 HyperSQL 表。");
        d.comment=catalog.front().value(0).toString();
        d.engine=catalog.front().value(1).toString();
        d.node.tableProperties["hsqlReadOnly"]=catalog.front().value(2).toBool();
        const auto stats=query("SELECT SPACE_ID,USED_SPACE,ALLOCATED_SPACE FROM INFORMATION_SCHEMA.SYSTEM_TABLESTATS"+filter);
        if (stats.size()==1 && !stats.front().value(0).isNull()) {
            d.tablespace=stats.front().value(0).toString();
            d.node.tableProperties["hsqlUsedSpace"]=stats.front().value(1);
            d.node.tableProperties["hsqlAllocatedSpace"]=stats.front().value(2);
        }
    } else {
        for (const auto& row : query("SELECT REMARKS FROM INFORMATION_SCHEMA.TABLES" + filter))
            d.comment = row[0].toString();
    }
    const auto generated = query("SELECT COLUMN_NAME,GENERATION_EXPRESSION,IDENTITY_GENERATION "
        "FROM INFORMATION_SCHEMA.COLUMNS" + filter + " AND (IS_GENERATED='ALWAYS' OR IS_IDENTITY='YES')");
    for (const auto& row : generated) {
        auto column = std::find_if(d.columns.begin(), d.columns.end(),
                                   [&](const auto& field) { return field.name == row[0].toString(); });
        if (column == d.columns.end()) continue;
        column->generatedExpression = row[1].toString();
        if (!row[2].toString().isEmpty()) column->generation = row[2].toString();
        column->protectedReason = "已有标识或生成字段请通过 SQL 修改。";
    }

    QSet<QString> nullPolicies;
    if (!hsql) for (const auto& row : query("SELECT TABLE_NAME FROM INFORMATION_SCHEMA.COLUMNS "
                                 "WHERE TABLE_SCHEMA='INFORMATION_SCHEMA' AND COLUMN_NAME='NULLS_DISTINCT'"))
        nullPolicies.insert(row[0].toString());
    const auto policy = [&](const QString& tableName, const QString& alias) {
        return nullPolicies.contains(tableName) ? alias + ".NULLS_DISTINCT" : QString("NULL");
    };

    QMap<QString, QStringList> fields;
    for (const auto& row : query("SELECT CONSTRAINT_NAME,COLUMN_NAME FROM INFORMATION_SCHEMA.KEY_COLUMN_USAGE" +
                                 filter + " ORDER BY CONSTRAINT_NAME,ORDINAL_POSITION"))
        fields[row[0].toString()] << row[1].toString();

    const auto constraints = query("SELECT c.CONSTRAINT_NAME,c.CONSTRAINT_TYPE,cc.CHECK_CLAUSE," +
        policy("TABLE_CONSTRAINTS", "c") + " FROM INFORMATION_SCHEMA.TABLE_CONSTRAINTS c "
        "LEFT JOIN INFORMATION_SCHEMA.CHECK_CONSTRAINTS cc ON cc.CONSTRAINT_CATALOG=c.CONSTRAINT_CATALOG "
        "AND cc.CONSTRAINT_SCHEMA=c.CONSTRAINT_SCHEMA AND cc.CONSTRAINT_NAME=c.CONSTRAINT_NAME "
        "WHERE c." + scope + "c." + table +
        " AND c.CONSTRAINT_TYPE IN ('CHECK','UNIQUE') ORDER BY c.CONSTRAINT_NAME");
    for (const auto& row : constraints) {
        TableObject object;
        object.originalName = object.name = row[0].toString();
        if (row[1].toString() == "CHECK") {
            object.kind = Kind::Check;
            object.expression = row[2].toString();
            if (object.expression.isEmpty()) object.protectedReason = "检查约束表达式不可见。";
        } else {
            object.kind = Kind::Index;
            object.unique = object.constraint = true;
            object.columns = fields.value(object.name);
            object.expression = formatIdentifierList(object.columns, kind);
            const auto nulls = row[3].toString();
            if (object.columns.isEmpty() || (!nulls.isEmpty() && nulls != "YES"))
                object.protectedReason = "此唯一约束使用额外的 NULL 比较规则或字段不可见，请使用 SQL 修改。";
        }
        d.objects << object;
    }

    const auto foreignKeys = query("SELECT fk.CONSTRAINT_NAME,fk.COLUMN_NAME,pk.TABLE_SCHEMA,"
        "pk.TABLE_NAME,pk.COLUMN_NAME,r.DELETE_RULE,r.UPDATE_RULE,"+
        QString(hsql ? "'YES'" : "c.ENFORCED")+" "
        "FROM INFORMATION_SCHEMA.KEY_COLUMN_USAGE fk "
        "JOIN INFORMATION_SCHEMA.REFERENTIAL_CONSTRAINTS r ON r.CONSTRAINT_CATALOG=fk.CONSTRAINT_CATALOG "
        "AND r.CONSTRAINT_SCHEMA=fk.CONSTRAINT_SCHEMA AND r.CONSTRAINT_NAME=fk.CONSTRAINT_NAME "
        "JOIN INFORMATION_SCHEMA.TABLE_CONSTRAINTS c ON c.CONSTRAINT_CATALOG=fk.CONSTRAINT_CATALOG "
        "AND c.CONSTRAINT_SCHEMA=fk.CONSTRAINT_SCHEMA AND c.CONSTRAINT_NAME=fk.CONSTRAINT_NAME "
        "LEFT JOIN INFORMATION_SCHEMA.KEY_COLUMN_USAGE pk ON pk.CONSTRAINT_CATALOG=r.UNIQUE_CONSTRAINT_CATALOG "
        "AND pk.CONSTRAINT_SCHEMA=r.UNIQUE_CONSTRAINT_SCHEMA AND pk.CONSTRAINT_NAME=r.UNIQUE_CONSTRAINT_NAME "
        "AND pk.ORDINAL_POSITION=fk.POSITION_IN_UNIQUE_CONSTRAINT "
        "WHERE fk." + scope + "fk." + table + " ORDER BY fk.CONSTRAINT_NAME,fk.ORDINAL_POSITION");
    for (const auto& row : foreignKeys) {
        const auto name = row[0].toString();
        if (d.objects.isEmpty() || d.objects.back().kind != Kind::ForeignKey || d.objects.back().name != name) {
            TableObject object;
            object.kind = Kind::ForeignKey;
            object.originalName = object.name = name;
            object.referenceSchema = row[2].toString();
            object.referenceTable = row[3].toString();
            object.onDelete = row[5].toString();
            object.onUpdate = row[6].toString();
            object.enabled = row[7].toString() != "NO";
            d.objects << object;
        }
        auto& object = d.objects.back();
        object.columns << row[1].toString();
        object.referenceColumns << row[4].toString();
        if (!object.enabled || row[4].toString().isEmpty())
            object.protectedReason = "此外键已随表禁用或引用定义不可见，请使用 SQL 修改。";
    }

    if (hsql) {
        const auto indexes = query("SELECT INDEX_NAME,NON_UNIQUE,COLUMN_NAME FROM INFORMATION_SCHEMA.SYSTEM_INDEXINFO "
            "WHERE TABLE_SCHEM="+lit(d.node.schema,kind)+" AND "+table+" AND TYPE=3 ORDER BY INDEX_NAME,ORDINAL_POSITION");
        static const QRegularExpression reserved(R"(\ASYS_(IDX|PK|REF|CT|FK)_)");
        for (const auto& row : indexes) {
            const auto index = row.value(0).toString();
            const auto column = row.value(2).toString();
            if (index.isEmpty() || column.isEmpty() || reserved.match(index).hasMatch()) continue;
            if (d.objects.isEmpty() || d.objects.back().kind!=Kind::Index ||
                d.objects.back().constraint || d.objects.back().name!=index) {
                TableObject object;
                object.kind=Kind::Index;
                object.name=object.originalName=index;
                object.unique=!row.value(1).toBool();
                d.objects<<object;
            }
            auto& object=d.objects.back();
            object.columns<<column;
            object.expression=formatIdentifierList(object.columns,kind);
        }
        return;
    }
    const auto indexes = query("SELECT i.INDEX_NAME,i.INDEX_SCHEMA,i.INDEX_TYPE_NAME,c.COLUMN_NAME,"
        "c.ORDERING_SPECIFICATION,c.NULL_ORDERING,c.IS_UNIQUE,i.REMARKS," + policy("INDEXES", "i") +
        " FROM INFORMATION_SCHEMA.INDEXES i JOIN INFORMATION_SCHEMA.INDEX_COLUMNS c "
        "ON c.INDEX_CATALOG=i.INDEX_CATALOG AND c.INDEX_SCHEMA=i.INDEX_SCHEMA AND c.INDEX_NAME=i.INDEX_NAME "
        "WHERE i." + scope + "i." + table +
        " AND NOT i.IS_GENERATED ORDER BY i.INDEX_NAME,c.ORDINAL_POSITION");
    for (const auto& row : indexes) {
        const auto name = row[0].toString();
        if (d.objects.isEmpty() || d.objects.back().kind != Kind::Index ||
            d.objects.back().constraint || d.objects.back().name != name) {
            TableObject object;
            object.kind = Kind::Index;
            object.originalName = object.name = name;
            object.unique = row[2].toString() == "UNIQUE INDEX";
            object.comment = row[7].toString();
            const auto type = row[2].toString();
            const auto nulls = row[8].toString();
            if (row[1].toString() != d.node.schema || (type != "INDEX" && type != "UNIQUE INDEX") ||
                !object.comment.isEmpty() || (!nulls.isEmpty() && nulls != "YES"))
                object.protectedReason = "索引包含额外的属性，请使用 SQL 修改。";
            d.objects << object;
        }
        auto& object = d.objects.back();
        if (object.unique && !row[6].toBool())
            object.protectedReason = "带 INCLUDE 字段的索引请使用 SQL 修改。";
        auto term = quoteIdentifier(row[3].toString(), K::H2);
        if (row[4].toString() == "DESC") term += " DESC";
        const auto nulls = row[5].toString();
        if (nulls == "FIRST" || nulls == "LAST") term += " NULLS " + nulls;
        if (!object.expression.isEmpty()) object.expression += ", ";
        object.expression += term;
    }
}

void sqliteDetails(Database& db,const ConnectionProfile&,TableDefinition& d,const Cancellation& cancel){auto schema=d.node.schema.isEmpty()?QString("main"):d.node.schema;auto qschema=quoteIdentifier(schema,K::SQLite);auto r=read(db,"SELECT sql FROM "+qschema+".sqlite_schema WHERE type='table' AND name="+lit(d.node.object,K::SQLite),cancel);if(r.rows.isEmpty())fail("表不存在");d.rawSql=r.rows[0][0].toString();auto ts=tokens(d.rawSql,K::SQLite);int depth=0,end=0;for(auto t:ts){if(t.text=="(")++depth;else if(t.text==")" && --depth==0){end=t.end;break;}}auto tail=slice(d.rawSql,end,d.rawSql.toUtf8().size()).toUpper();d.withoutRowid=tail.contains("WITHOUT ROWID");d.strict=tail.contains("STRICT");int ordinal=0;
    for(auto part:commaParts(paren(d.rawSql))){auto pts=tokens(part,K::SQLite);if(pts.isEmpty())continue;int first=0;QString cname;if(pts[first].text.compare("CONSTRAINT",Qt::CaseInsensitive)==0 && pts.size()>2){cname=unquote(pts[1].text);first=2;}auto word=pts[first].text.toUpper();const bool table=word=="PRIMARY" || word=="UNIQUE" || word=="CHECK" || word=="FOREIGN";
        if(table && word=="PRIMARY"){d.primaryKeyName=cname;continue;}
        auto col=std::find_if(d.columns.begin(),d.columns.end(),[&](const auto& c){return c.name==unquote(pts[0].text);});
        if(!table && col==d.columns.end())fail("无法完整解析 SQLite 字段定义");
        auto addConstraint=[&](QString clause,QString type,QString constraintName,QString column){TableObject o;o.originalName=o.name=constraintName.isEmpty()?QString(type.toLower()+"_"+QString::number(++ordinal)):constraintName;o.sql=clause;if(type=="CHECK"){o.kind=TableObjectKind::Check;o.expression=paren(clause);}else if(type=="UNIQUE"){o.kind=TableObjectKind::Index;o.constraint=o.unique=true;o.expression=column.isEmpty()?paren(clause):quoteIdentifier(column,K::SQLite);if(!column.isEmpty())o.sql="UNIQUE ("+quoteIdentifier(column,K::SQLite)+")"+clause.mid(QString("UNIQUE").size());}else{o.kind=TableObjectKind::ForeignKey;o.columns=column.isEmpty()?parseIdentifierList(paren(clause)):QStringList{column};foreignRule(o,clause);if(!column.isEmpty())o.sql="FOREIGN KEY ("+quoteIdentifier(column,K::SQLite)+") "+clause;}d.objects<<o;};
        if(table){addConstraint(part,word=="FOREIGN"?"FOREIGN":word,cname,{});continue;}
        col->attributes.clear();for(int i=1;i<pts.size();++i){auto token=pts[i];auto w=token.text.toUpper();if(w=="AUTOINCREMENT")col->autoIncrement=true;if(w=="COLLATE" && i+1<pts.size())col->collation=unquote(pts[++i].text);
            if(w=="GENERATED" || w=="AS"){auto start=i;while(i<pts.size() && pts[i].text!="(")++i;if(i<pts.size()){int j=i,level=0;for(;j<pts.size();++j){if(pts[j].text=="(")++level;if(pts[j].text==")" && --level==0)break;}if(j>=pts.size())fail("生成字段定义未闭合");col->generatedExpression=slice(part,pts[i].end,pts[j].begin);col->generation=j+1<pts.size() && pts[j+1].text.compare("STORED",Qt::CaseInsensitive)==0?"STORED":"VIRTUAL";col->protectedReason.clear();i=j+1;Q_UNUSED(start);}}
            if(w=="CHECK" || w=="UNIQUE" || w=="REFERENCES"){int stop=pts.size();if(w=="CHECK"){int j=i+1,level=0;for(;j<pts.size();++j){if(pts[j].text=="(")++level;if(pts[j].text==")" && --level==0){stop=j+1;break;}}}else if(w=="UNIQUE"){stop=i+1;if(stop<pts.size() && pts[stop].text.compare("ON",Qt::CaseInsensitive)==0)stop=qMin(stop+3,int(pts.size()));}
                auto clause=slice(part,token.begin,stop<pts.size()?pts[stop].begin:part.toUtf8().size());addConstraint(clause,w=="REFERENCES"?"FOREIGN":w,cname,col->name);i=stop-1;}
        }
    }
    r=read(db,"SELECT name,sql FROM "+qschema+".sqlite_schema WHERE tbl_name="+lit(d.node.object,K::SQLite)+" AND type IN ('index','trigger') AND sql IS NOT NULL ORDER BY type,name",cancel);for(auto row:r.rows){TableObject o;o.name=o.originalName=row[0].toString();auto ddl=row[1].toString();o.kind=ddl.trimmed().startsWith("CREATE TRIGGER",Qt::CaseInsensitive)?TableObjectKind::Trigger:TableObjectKind::Index;if(o.kind==TableObjectKind::Trigger)o.sql=ddl;else{o.unique=ddl.contains(QRegularExpression("^CREATE\\s+UNIQUE\\s+INDEX",QRegularExpression::CaseInsensitiveOption));parseIndex(o,ddl,K::SQLite);}d.objects<<o;}
}
}
TableDefinition design::readDuckDbTable(Database& db, const CatalogNode& node,
                                       const Cancellation& cancel, bool details) {
    TableDefinition definition;
    definition.node = node;
    definition.exists = true;
    const auto query = [&](const QString& sql) { return read(db, sql, cancel).rows; };
    const auto context = query("SELECT current_database(),current_schema()").value(0);
    definition.node.database = context.value(0).toString();
    if (definition.node.schema.isEmpty())
        definition.node.schema = context.value(1).toString();
    const auto filter = " WHERE database_name=current_database() AND schema_name=" +
        lit(definition.node.schema, K::DuckDb) + " AND table_name=" + lit(node.object, K::DuckDb);
    const bool view = node.kind == "view";
    const auto tableRows = query("SELECT sql,comment FROM " +
        (view ? "duckdb_views()" + QString(filter).replace("table_name=", "view_name=")
              : "duckdb_tables()" + filter));
    if (tableRows.isEmpty()) fail("未读取到 DuckDB 表定义");
    definition.rawSql = tableRows[0][0].toString();
    definition.comment = tableRows[0][1].toString();
    QSet<QString> generated;
    if (node.kind != "view") {
        for (const auto& part : commaParts(paren(definition.rawSql))) {
            const auto parts = tokens(part, K::DuckDb);
            for (int i = 1; i + 2 < parts.size(); ++i) {
                if (parts[i].kind == sql::TokenKind::Word &&
                    parts[i].text.compare("GENERATED", Qt::CaseInsensitive) == 0 &&
                    parts[i + 1].text.compare("ALWAYS", Qt::CaseInsensitive) == 0 &&
                    parts[i + 2].text.compare("AS", Qt::CaseInsensitive) == 0)
                    generated.insert(unquote(parts.front().text));
            }
        }
    }
    for (const auto& row : query("SELECT column_name,data_type,is_nullable,column_default,comment FROM duckdb_columns()" +
                                 filter + " ORDER BY column_index")) {
        TableColumn column;
        column.originalName = column.name = row[0].toString();
        column.type = row[1].toString();
        column.nullable = row[2].toBool();
        column.comment = row[4].toString();
        if (generated.contains(column.name)) {
            column.generatedExpression = row[3].toString();
            column.generation = "VIRTUAL";
            column.protectedReason = "已有生成字段请通过 SQL 修改。";
        } else {
            column.defaultExpression = row[3].toString();
        }
        definition.columns << column;
    }
    if (definition.columns.isEmpty()) fail("未读取到 DuckDB 字段");
    if (node.kind == "view") return definition;

    const auto constraintFilter = filter + (details ? " AND constraint_type<>'NOT NULL'"
                                                    : " AND constraint_type='PRIMARY KEY'");
    QMap<int, QStringList> constraintFields;
    for (const auto& row : query("SELECT constraint_index,UNNEST(constraint_column_names),"
                                 "generate_subscripts(constraint_column_names,1) AS position FROM duckdb_constraints()" +
                                 constraintFilter + " ORDER BY constraint_index,position"))
        constraintFields[row[0].toInt()] << row[1].toString();
    for (const auto& row : query("SELECT constraint_name,constraint_type,constraint_text,expression,"
                                 "constraint_index FROM duckdb_constraints()" +
                                 constraintFilter + " ORDER BY constraint_index")) {
        const auto type = row[1].toString();
        const auto fields = constraintFields.value(row[4].toInt());
        if (type == "PRIMARY KEY") {
            definition.primaryKeyName = row[0].toString();
            for (auto& column : definition.columns)
                column.primaryKey = fields.indexOf(column.name) + 1;
            continue;
        }
        TableObject object;
        object.originalName = object.name = row[0].toString();
        object.sql = row[2].toString();
        object.columns = fields;
        object.protectedReason = "DuckDB 的现有表不支持删除或替换此约束。";
        if (type == "CHECK") {
            object.kind = TableObjectKind::Check;
            object.expression = row[3].toString();
        } else if (type == "FOREIGN KEY") {
            object.kind = TableObjectKind::ForeignKey;
            foreignRule(object, object.sql);
            if (object.referenceSchema.isEmpty()) object.referenceSchema = definition.node.schema;
        } else if (type == "UNIQUE") {
            object.kind = TableObjectKind::Index;
            object.unique = object.constraint = true;
            object.expression = formatIdentifierList(fields, K::DuckDb);
        } else {
            continue;
        }
        definition.objects << object;
    }
    if (!details) return definition;
    for (const auto& row : query("SELECT index_name,is_unique,sql,comment FROM duckdb_indexes()" +
                                 filter + " ORDER BY index_name")) {
        TableObject object;
        object.originalName = object.name = row[0].toString();
        object.unique = row[1].toBool();
        object.method = "ART";
        object.comment = row[3].toString();
        parseIndex(object, row[2].toString(), K::DuckDb);
        if (object.expression.isEmpty() || object.method != "ART" || !object.comment.isEmpty())
            object.protectedReason = "带高级属性或注释的索引请通过 SQL 修改。";
        definition.objects << object;
    }
    definition.detailsLoaded = true;
    return definition;
}

bool readsEnforcedMySqlChecks(Database& db, const Cancellation& cancel) {
    if (cancel->load()) return false;
    try {
        const auto result = db.execute(
            "SELECT t.ENFORCED,c.CHECK_CLAUSE FROM information_schema.TABLE_CONSTRAINTS t "
            "JOIN information_schema.CHECK_CONSTRAINTS c ON 1=0",{1,8192,1024},cancel);
        return result.error.isEmpty() && !result.cancelled;
    } catch (const std::exception&) {
        return false;
    }
}

static void readMySqlFamilyTableStorage(Database& db, const ConnectionProfile& profile, TableDefinition& d,
                                  const Cancellation& cancel) {
    const auto definition = read(db, "SHOW CREATE TABLE " + tableQualifiedName(profile, d.node), cancel);
    const auto ddl = definition.rows.value(0).value(1).toString();
    if (ddl.isEmpty()) fail("未能读取表的存储定义");
    if (profile.driver == K::OceanBase) d.rawSql = ddl;
    static const QRegularExpression directive(
        R"(^/\*![0-9]+\s+TABLESPACE\s+(`(?:[^`]|``)+`|[\w$]+)\s*\*/$)",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression partition(
        R"(^/\*![0-9]+\s+PARTITION\b)", QRegularExpression::CaseInsensitiveOption);
    int depth = 0;
    const auto tokens = design::tokens(ddl,profile.driver);
    for (int i = 0; i < tokens.size(); ++i) {
        const auto& item = tokens[i];
        if (item.kind == sql::TokenKind::Symbol) {
            if (item.text == "(") ++depth;
            else if (item.text == ")") --depth;
        }
        if (depth != 0) continue;
        if (item.kind == sql::TokenKind::Comment) {
            const auto match = directive.match(item.text);
            if (match.hasMatch()) d.tablespace = design::unquote(match.captured(1));
            if (partition.match(item.text).hasMatch()) d.node.tableProperties["partitionedTable"] = true;
        } else if (item.kind == sql::TokenKind::Word && item.text.compare("PARTITION", Qt::CaseInsensitive) == 0) {
            d.node.tableProperties["partitionedTable"] = true;
        } else if ((profile.driver == K::OceanBase || profile.driver == K::PolarDbMySql ||
                    profile.driver == K::PolarDbXStandard || profile.driver == K::GreatSql) && item.kind == sql::TokenKind::Word &&
                   item.text.compare("TABLESPACE",Qt::CaseInsensitive) == 0) {
            int next = i + 1;
            if (tokens.value(next).text == "=") ++next;
            const auto space = tokens.value(next);
            if (space.kind == sql::TokenKind::Identifier || space.kind == sql::TokenKind::Word)
                d.tablespace = design::unquote(space.text);
        }
    }
}

void readKwDbRelationalDetails(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto kind = K::KwDb;
    const auto schema = lit(table.node.schema,kind);
    const auto name = lit(table.node.object,kind);
    const auto catalog = quoteIdentifier(table.node.database,kind) + ".pg_catalog.";
    const auto constraints = read(db,"SELECT c.conname,c.contype,c.condef,c.convalidated "
        "FROM "+catalog+"pg_constraint c JOIN "+catalog+"pg_class t ON t.oid=c.conrelid "
        "JOIN "+catalog+"pg_namespace n ON n.oid=t.relnamespace "
        "WHERE n.nspname="+schema+" AND t.relname="+name+" ORDER BY c.conname",cancel);
    QSet<QString> constraintIndexes;
    for (const auto& row : constraints.rows) {
        const auto type = row.value(1).toString();
        const auto definition = row.value(2).toString();
        TableObject object;
        object.name = object.originalName = row.value(0).toString();
        object.enabled = row.value(3).toBool();
        if (type=="p" || type=="u") constraintIndexes.insert(object.name);
        if (type=="u") {
            object.constraint = object.unique = true;
            object.expression = paren(definition,0,kind);
        } else if (type=="f") {
            object.kind = TableObjectKind::ForeignKey;
            object.columns = parseIdentifierList(paren(definition,0,kind),kind);
            foreignRule(object,definition,kind);
            if (object.referenceSchema.isEmpty()) object.referenceSchema = table.node.schema;
            if (object.referenceColumns.size()!=object.columns.size() || object.columns.isEmpty() ||
                definition.contains(" MATCH ",Qt::CaseInsensitive))
                object.protectedReason = "此 KWDB 外键包含复杂属性，请通过 SQL 调整。";
        } else if (type=="c") {
            object.kind = TableObjectKind::Check;
            object.expression = paren(definition,0,kind);
        } else continue;
        if (!object.enabled || (object.kind!=TableObjectKind::ForeignKey && object.expression.isEmpty()))
            object.protectedReason = "缺少可编辑的 KWDB 约束定义。";
        table.objects << object;
    }
    const auto indexes = read(db,"SELECT indexname,indexdef FROM "+catalog+
        "pg_indexes WHERE schemaname="+schema+" AND tablename="+name+" ORDER BY indexname",cancel);
    for (const auto& row : indexes.rows) {
        const auto indexName = row.value(0).toString();
        if (constraintIndexes.contains(indexName)) continue;
        const auto definition = row.value(1).toString();
        TableObject object;
        object.name = object.originalName = indexName;
        object.unique = definition.startsWith("CREATE UNIQUE ",Qt::CaseInsensitive);
        parseIndex(object,definition,kind);
        if (object.expression.isEmpty() || !object.sql.isEmpty())
            object.protectedReason = "此 KWDB 索引包含复杂属性，请通过 SQL 调整。";
        table.objects << object;
    }
    const auto tables = read(db,"SHOW TABLES FROM "+kwdbSchemaName(table.node)+" WITH COMMENT",cancel);
    for (const auto& row : tables.rows)
        if (row.value(0).toString()==table.node.object) table.comment = row.value(2).toString();
}

void readTableDetails(Database& db,const ConnectionProfile& p,TableDefinition& d,const Cancellation& cancel){auto k=p.driver;auto q=[&](const QString& s){return read(db,s,cancel);};auto l=[&](QString s){return lit(s,k);};auto table=tableQualifiedName(p,d.node);auto filter=" WHERE table_schema="+l(mysql(k)?d.node.database:d.node.schema)+" AND table_name="+l(d.node.object);
    if(k==K::SQLite){sqliteDetails(db,p,d,cancel);d.detailsLoaded=true;return;}
    if(k==K::Dameng){
        damengDetails(db,d,cancel);
    }else if(k==K::Firebird){
        readFirebirdTableDetails(db,d,cancel);
    }else if(k==K::Db2){
        readDb2TableDetails(db,d,cancel);
    }else if(k==K::Derby){
        readDerbyTableDetails(db,p,d,cancel);
    }else if(isH2Family(k) || k==K::HsqlDb){
        h2AndHsqlDetails(db,k,d,cancel);
    }else if(mysql(k)){
        auto mode=q("SELECT @@SESSION.sql_mode");if(!mode.rows.isEmpty())d.sqlMode=mode.rows[0][0].toString();
        auto r=q("SELECT engine,table_collation,row_format,table_comment FROM information_schema.tables"+filter);if(!r.rows.isEmpty()){d.engine=r.rows[0][0].toString();d.collation=r.rows[0][1].toString();d.charset=d.collation.section('_',0,0);d.rowFormat=r.rows[0][2].toString();d.comment=r.rows[0][3].toString();}
        if (k == K::OceanBase || ((usesStandardMySqlDialect(k) || k == K::PolarDbMySql || k == K::PolarDbXStandard || k == K::GreatSql) &&
            d.engine.compare("InnoDB",Qt::CaseInsensitive)==0))
            readMySqlFamilyTableStorage(db,p,d,cancel);
        r=q("SELECT index_name,non_unique,seq_in_index,column_name,sub_part,collation,index_type,index_comment FROM information_schema.statistics"+filter+" ORDER BY index_name,seq_in_index");QMap<QString,int> indexes;for(auto row:r.rows){auto name=row[0].toString();if(name=="PRIMARY"){if(k==K::OceanBase && row[3].toString()=="__pk_increment" && std::none_of(d.columns.cbegin(),d.columns.cend(),[](const auto& c){return c.name=="__pk_increment";}))continue;d.primaryKeyName=name;for(auto& column:d.columns)if(column.name==row[3].toString())column.primaryKey=row[2].toInt();continue;}if(!indexes.contains(name)){TableObject o;o.originalName=o.name=name;o.unique=!row[1].toBool();o.method=row[6].toString();o.comment=row[7].toString();indexes[name]=d.objects.size();d.objects<<o;}auto& o=d.objects[indexes[name]];if(row[3].isNull()){o.protectedReason="表达式索引请使用完整定义编辑";continue;}QString field=quoteIdentifier(row[3].toString(),k);if(!row[4].isNull())field+="("+row[4].toString()+")";if(row[5].toString()=="D")field+=" DESC";if(!o.expression.isEmpty())o.expression+=", ";o.expression+=field;}
        if (k == K::GoldenDb && !d.rawSql.isEmpty()) {
            readGoldenDbIndexes(d);
            if (goldenDbCatalogAvailable(db,"SELECT owner,table_name,tablespace_name FROM all_tables WHERE 1=0",cancel)) {
                const auto space = db.executeBound("SELECT tablespace_name FROM all_tables WHERE owner=? AND table_name=?",
                    {d.node.database,d.node.object},{2,8192,2048},cancel);
                if (space.cancelled || cancel->load()) fail("操作已停止");
                if (space.error.isEmpty() && !space.truncated && !space.cellTruncated && space.rows.size()==1)
                    d.tablespace=space.rows.front().value(0).toString();
            }
        }
        if (k == K::TiDB) readTiDbIndexOptions(db, d, indexes, cancel);
        if (k == K::PolarDbX) {
            const auto definition = q("SHOW CREATE TABLE " + table);
            readPolarDbXDistributedIndexes(definition.rows.value(0).value(1).toString(), d);
        }
        if (!indexes.isEmpty() && (k == K::OceanBase || ((k == K::CustomMySql || k == K::PolarDbMySql || k == K::PolarDbXStandard || k == K::GreatSql) &&
            QVersionNumber::fromString(db.serverVersion()) >= QVersionNumber(8,0)))) {
            const auto states = q("SELECT DISTINCT index_name,is_visible FROM information_schema.statistics" + filter);
            for (const auto& row : states.rows)
                if (indexes.contains(row[0].toString()))
                    d.objects[indexes.value(row[0].toString())].enabled = row[1].toString() != "NO";
        }
        if (k != K::TdSql && (k != K::GoldenDb ||
            goldenDbCatalogAvailable(db,"SELECT constraint_name FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE 1=0",cancel))) {
        r=q("SELECT k.constraint_name,k.column_name,k.referenced_table_schema,k.referenced_table_name,k.referenced_column_name,r.delete_rule,r.update_rule FROM information_schema.key_column_usage k JOIN information_schema.referential_constraints r ON r.constraint_schema=k.constraint_schema AND r.constraint_name=k.constraint_name AND r.table_name=k.table_name WHERE k.table_schema="+l(d.node.database)+" AND k.table_name="+l(d.node.object)+" ORDER BY k.constraint_name,k.ordinal_position");QMap<QString,int> fks;for(auto row:r.rows){auto name=row[0].toString();if(!fks.contains(name)){TableObject o;o.kind=TableObjectKind::ForeignKey;o.originalName=o.name=name;o.referenceSchema=row[2].toString();o.referenceTable=row[3].toString();o.onDelete=row[5].toString();o.onUpdate=row[6].toString();fks[name]=d.objects.size();d.objects<<o;}auto& o=d.objects[fks[name]];o.columns<<row[1].toString();o.referenceColumns<<row[4].toString();}
        }
        const auto serverVersion = db.serverVersion();
        const auto version = detectVersion(k,serverVersion);
        if (k == K::TiDB) {
            const auto nativeVersion = compilerDistributedMySqlVersion(k,DatabaseVersion::Auto,version,serverVersion);
            if (nativeVersion && nativeVersion->couldMeet(5,0) && !d.primaryKeyName.isEmpty()) {
                const auto layout = q("SELECT TIDB_PK_TYPE FROM information_schema.tables" + filter);
                d.node.tableProperties["tiDbPrimaryKeyType"] = layout.rows.value(0).value(0).toString();
            }
            if (nativeVersion && nativeVersion->couldMeet(7,2))
                readMySqlFamilyChecks(q("SHOW CREATE TABLE " + table).rows.value(0).value(1).toString(), k, d);
        } else if (k == K::OceanBase || k == K::Dolt || ((k == K::TdSql || k == K::GoldenDb) && !d.rawSql.isEmpty())) {
            if (k == K::Dolt)
                d.rawSql = q("SHOW CREATE TABLE " + table).rows.value(0).value(1).toString();
            readMySqlFamilyChecks(d.rawSql,k,d);
        } else if (k != K::GoldenDb && ((k == K::CustomMySql || k == K::PolarDbMySql || k == K::PolarDbX || k == K::PolarDbXStandard || k == K::GreatSql) ? readsEnforcedMySqlChecks(db,cancel) :
                   version != DatabaseVersion::MySQL5_7 && version != DatabaseVersion::Unknown)) {
            r=q("SELECT c.constraint_name,c.check_clause"+QString(usesStandardMySqlDialect(k) || k==K::PolarDbMySql || k==K::PolarDbX || k==K::PolarDbXStandard || k==K::GreatSql?",t.enforced":"")+" FROM information_schema.check_constraints c JOIN information_schema.table_constraints t ON t.constraint_schema=c.constraint_schema AND t.constraint_name=c.constraint_name"+QString(k==K::MariaDB?" AND c.table_name=t.table_name":"")+" WHERE t.table_schema="+l(d.node.database)+" AND t.table_name="+l(d.node.object)+" AND t.constraint_type='CHECK' ORDER BY c.constraint_name");for(auto row:r.rows){TableObject o;o.kind=TableObjectKind::Check;o.originalName=o.name=row[0].toString();o.expression=row[1].toString();if(usesStandardMySqlDialect(k) || k==K::PolarDbMySql || k==K::PolarDbX || k==K::PolarDbXStandard || k==K::GreatSql)o.expression=design::mysqlMetadataExpression(o.expression,o.protectedReason);else if(k==K::MariaDB && o.expression.contains('\\'))o.protectedReason="检查表达式含复杂转义，请使用完整 SQL 修改该约束。";if(row.size()>2)o.enabled=row[2].toString()!="NO";d.objects<<o;}}
        if (k != K::TiDB && k != K::PolarDbX && k != K::TdSql) {
        r=q("SELECT trigger_name FROM information_schema.triggers WHERE trigger_schema="+l(d.node.database)+" AND event_object_table="+l(d.node.object)+" ORDER BY trigger_name");for(auto row:r.rows){TableObject o;o.kind=TableObjectKind::Trigger;o.originalName=o.name=row[0].toString();auto ddl=q("SHOW CREATE TRIGGER "+qualifiedObject(p,d.node,o.name));if(ddl.rows.isEmpty())fail("未读取到触发器定义");int col=ddl.columns.indexOf("SQL Original Statement");if(col<0)col=2;if(ddl.rows[0].size()<=col)fail("触发器定义格式不完整");o.sql=ddl.rows[0][col].toString();if(ddl.rows[0].size()>1)o.sqlMode=ddl.rows[0][1].toString();
            if (k == K::GreatSql) {
                const auto status = ddl.columns.indexOf("Status");
                o.enabled = status < 0 || ddl.rows.front().value(status).toString() != "DISABLED";
                if (!o.enabled) o.protectedReason = "已停用的触发器通过对象菜单管理。";
            }
            d.objects<<o;}
        }
    }else if(quesail::usesNativePostgres(k) || usesGaussJdbc(k) || usesPostgresTableDesignJdbc(k)){
        if (k==K::CockroachDb || k==K::Doltgres)
            d.rawSql=q("SHOW CREATE TABLE "+table).rows.value(0).value(1).toString();
        if (k==K::OpenTenBase) {
            d.rawSql=q(definitionSql(p,d.node)).rows.value(0).value(0).toString();
        } else if (usesGaussCatalog(k)) {
            try {
                d.rawSql=q("SELECT pg_get_tabledef("+l(table)+")").rows.value(0).value(0).toString();
            } catch (const std::runtime_error&) {
                if (cancel->load()) throw;
            }
        }
        const PostgresCatalogNames names(k);
        const auto catalog = [&names](const QString& name) { return names.object(name); };
        const auto function = [&names](const QString& name) { return names.object("get_"+name); };
        const auto classes = catalog("class");
        const auto namespaces = catalog("namespace");
        const auto descriptions = catalog("description");
        const auto constraints = catalog("constraint");
        const auto attributes = catalog("attribute");
        const bool useDatabaseDefault = hasGaussDatabaseNode(k) || usesPostgresDatabaseCatalogJdbc(k) || k==K::HighGo || usesGaussWireCatalog(k) || usesPostgresCoordinator(k);
        const auto defaultTablespace = useDatabaseDefault ? QString(",default_space.spcname") : QString{};
        const auto defaultJoin = useDatabaseDefault ?
            " LEFT JOIN "+catalog("database")+" database_entry ON database_entry.datname="+names.builtin("current_database")+"() "
            "LEFT JOIN "+catalog("tablespace")+" default_space ON default_space.oid=database_entry.dattablespace" : QString{};
        const auto scope = q("SELECT c.oid,COALESCE(d.description,''),COALESCE(t.spcname"+defaultTablespace+",'') FROM "+classes+
            " c JOIN "+namespaces+" n ON n.oid=c.relnamespace LEFT JOIN "+catalog("tablespace")+
            " t ON t.oid=c.reltablespace"+defaultJoin+" LEFT JOIN "+descriptions+" d ON d.objoid=c.oid "
            "AND d.classoid='"+classes+"'::regclass AND d.objsubid=0 WHERE n.nspname="+l(d.node.schema)+
            " AND c.relname="+l(d.node.object));
        if (scope.rows.size()!=1) fail("无法唯一确定表所属的 Schema 和目录对象");
        const auto oid=scope.rows[0][0].toString();
        if (!QRegularExpression(R"(\A[0-9]+\z)").match(oid).hasMatch()) fail("数据库返回了无效的表 OID");
        d.comment=scope.rows[0][1].toString();
        d.tablespace=scope.rows[0][2].toString();
        if (k==K::Cloudberry) {
            const auto layout=q("SELECT pg_catalog.pg_get_table_distributedby(c.oid),a.amname "
                "FROM pg_catalog.pg_class c LEFT JOIN pg_catalog.pg_am a ON a.oid=c.relam WHERE c.oid="+oid);
            d.cloudberryDistribution=layout.rows.value(0).value(0).toString();
            d.engine=layout.rows.value(0).value(1).toString();
        }
        auto r=q("SELECT a.attname,COALESCE(d.description,'') FROM "+attributes+" a LEFT JOIN "+
            descriptions+" d ON d.objoid=a.attrelid AND d.classoid='"+classes+"'::regclass "
            "AND d.objsubid=a.attnum WHERE a.attrelid="+oid+" AND a.attnum>0 AND NOT a.attisdropped");
        for (const auto& row : r.rows)
            for (auto& column : d.columns)
                if (column.name==row[0].toString()) column.comment=row[1].toString();
        r=q("SELECT c.conname,c.contype,"+function("constraintdef")+"(c.oid,true),c.condeferrable::int,"
            "c.condeferred::int,c.convalidated::int,ns.nspname,ref.relname"+
            QString(k==K::CockroachDb ?
                ",EXISTS(SELECT 1 FROM pg_catalog.pg_constraint f WHERE f.contype='f' AND f.conindid=c.conindid)::int" : "")+
            " FROM "+constraints+" c LEFT JOIN "+
            classes+" ref ON ref.oid=c.confrelid LEFT JOIN "+namespaces+" ns ON ns.oid=ref.relnamespace "
            "WHERE c.conrelid="+oid+" ORDER BY c.conname");
        for (const auto& row : r.rows) {
            const auto type = row[1].toString();
            if (type == "p") {
                d.primaryKeyName = row[0].toString();
                continue;
            }
            if (type != "u" && type != "f" && type != "c") continue;
            TableObject object;
            object.name = object.originalName = row[0].toString();
            const auto definition = row[2].toString();
            object.deferrable = row[3].toBool();
            object.initiallyDeferred = row[4].toBool();
            object.enabled = row[5].toBool();
            if (type == "u") {
                object.kind = TableObjectKind::Index;
                object.constraint = object.unique = true;
                object.expression = paren(definition,0,k);
                if (k==K::CockroachDb && row.value(8).toBool())
                    object.protectedReason="此唯一约束被外键引用，请先处理依赖关系";
            } else if (type == "c") {
                object.kind = TableObjectKind::Check;
                object.expression = paren(definition,0,k);
            } else {
                object.kind = TableObjectKind::ForeignKey;
                object.columns = parseIdentifierList(paren(definition,0,k));
                foreignRule(object, definition,k);
                object.referenceSchema = row[6].toString();
                object.referenceTable = row[7].toString();
            }
            static const QRegularExpression advanced(
                R"(\b(?:NULLS\s+NOT\s+DISTINCT|INCLUDE\s*\(|MATCH\s+(?:FULL|PARTIAL)|NO\s+INHERIT|WITHOUT\s+OVERLAPS|PERIOD\s+))",
                QRegularExpression::CaseInsensitiveOption);
            if (advanced.match(definition).hasMatch() || ((usesGaussCatalog(k) || usesPostgresTableDesignJdbc(k)) && !object.enabled) ||
                (object.kind==TableObjectKind::ForeignKey && object.referenceColumns.size()!=object.columns.size())) {
                object.sql = definition;
                object.protectedReason = "此约束包含高级属性，请使用 SQL 修改。";
            }
            d.objects << object;
        }
        const auto indexTablespaces = supportsIndexTablespace(k);
        r=q("SELECT c.relname,"+function("indexdef")+"(i.indexrelid),i.indisunique::int,"
            "COALESCE(d.description,''),i.indisvalid::int,i.indexrelid" +
            QString(indexTablespaces ? ",COALESCE(s.spcname,''),c.relkind" : "") +
            " FROM "+catalog("index")+" i JOIN "+classes+
            " c ON c.oid=i.indexrelid LEFT JOIN "+descriptions+" d ON d.objoid=c.oid AND "
            "d.classoid='"+classes+"'::regclass AND d.objsubid=0 "+
            QString(indexTablespaces ? "LEFT JOIN pg_catalog.pg_tablespace s ON s.oid=c.reltablespace " : "") +
            "WHERE i.indrelid="+oid+" AND NOT i.indisprimary AND NOT EXISTS(SELECT 1 FROM "+constraints+
            " t WHERE t.conindid=i.indexrelid AND t.conrelid=i.indrelid AND t.contype IN ('p','u','x')) ORDER BY c.relname");
        for (const auto& row : r.rows) {
            TableObject object;
            object.name=object.originalName=row[0].toString();
            object.unique=row[2].toBool();
            object.comment=row[3].toString();
            if (indexTablespaces) {
                object.tablespace = row[6].toString();
                object.tablespaceMovable = row[7].toString() == "i";
            }
            parseIndex(object,row[1].toString(),k);
            if (row[1].toString().isEmpty() || !row[4].toBool())
                object.protectedReason="索引定义不可见或索引无效，请使用 SQL 修改";
            if (k==K::CockroachDb && !object.sql.isEmpty())
                object.protectedReason="此索引包含存储列、分区或可见性等属性，请使用 SQL 修改";
            if (k==K::YugabyteDb) {
                const auto indexOid=row[5].toString();
                if (!QRegularExpression(R"(\A[0-9]+\z)").match(indexOid).hasMatch())
                    fail("数据库返回了无效的索引 OID");
                const auto layout=q("SELECT num_tablets,num_hash_key_columns FROM yb_table_properties("+indexOid+"::oid)");
                if (layout.rows.isEmpty() || !object.sql.isEmpty() ||
                    (layout.rows[0][0].toInt()>1 && layout.rows[0][1].toInt()==0))
                    object.protectedReason="请通过 SQL 修改包含分片边界或高级属性的索引";
            }
            d.objects << object;
        }
        if ((!usesPostgresTableDesignJdbc(k) || k==K::GaussDb) && !isDistributedPostgres(k)) {
            r=q("SELECT tgname,pg_get_triggerdef(oid,true),tgenabled FROM pg_trigger WHERE tgrelid="+
                oid+" AND NOT tgisinternal ORDER BY tgname");
            for (const auto& row : r.rows) {
                TableObject object;
                object.kind=TableObjectKind::Trigger;
                object.name=object.originalName=row[0].toString();
                object.sql=row[1].toString();
                object.enabled=row[2].toString()!="D";
                if(row[2].toString()=="A" || row[2].toString()=="R")
                    object.protectedReason="ALWAYS / REPLICA 触发器请保留原激活策略并使用 SQL 修改";
                d.objects << object;
            }
        }
    }else if(k==K::SQLServer){
        auto oid="OBJECT_ID("+l(table)+")";auto r=q("SELECT CONVERT(nvarchar(max),ep.value),ep.minor_id FROM sys.extended_properties ep WHERE ep.class=1 AND ep.major_id="+oid+" AND ep.name=N'MS_Description'");for(auto row:r.rows){if(row[1].toInt()==0)d.comment=row[0].toString();}
        r=q("SELECT c.name,CONVERT(nvarchar(max),ep.value),dc.name FROM sys.columns c LEFT JOIN sys.extended_properties ep ON ep.class=1 AND ep.major_id=c.object_id AND ep.minor_id=c.column_id AND ep.name=N'MS_Description' LEFT JOIN sys.default_constraints dc ON dc.object_id=c.default_object_id WHERE c.object_id="+oid);for(auto row:r.rows)for(auto& c:d.columns)if(c.name==row[0].toString()){c.comment=row[1].toString();c.defaultConstraint=row[2].toString();}
        r=q("SELECT i.name,i.is_unique,i.is_primary_key,i.is_unique_constraint,i.type_desc,c.name,ic.is_descending_key,ic.is_included_column,i.filter_definition FROM sys.indexes i JOIN sys.index_columns ic ON ic.object_id=i.object_id AND ic.index_id=i.index_id JOIN sys.columns c ON c.object_id=ic.object_id AND c.column_id=ic.column_id WHERE i.object_id="+oid+" AND i.name IS NOT NULL ORDER BY i.index_id,ic.key_ordinal,ic.index_column_id");QMap<QString,int> indexes;for(auto row:r.rows){auto name=row[0].toString();if(row[2].toBool()){d.primaryKeyName=name;continue;}if(!indexes.contains(name)){TableObject o;o.name=o.originalName=name;o.unique=row[1].toBool();o.constraint=row[3].toBool();o.method=row[4].toString();o.predicate=row[8].toString();indexes[name]=d.objects.size();d.objects<<o;}auto& o=d.objects[indexes[name]];if(row[7].toBool()){o.protectedReason="包含列索引请使用 SQL 修改，以保留 INCLUDE 列";continue;}if(!o.expression.isEmpty())o.expression+=", ";o.expression+=quoteIdentifier(row[5].toString(),k)+(row[6].toBool()?" DESC":"");}
        r=q("SELECT f.name,c.name,rs.name,rt.name,rc.name,f.delete_referential_action_desc,f.update_referential_action_desc,f.is_disabled FROM sys.foreign_keys f JOIN sys.foreign_key_columns fc ON fc.constraint_object_id=f.object_id JOIN sys.columns c ON c.object_id=fc.parent_object_id AND c.column_id=fc.parent_column_id JOIN sys.tables rt ON rt.object_id=fc.referenced_object_id JOIN sys.schemas rs ON rs.schema_id=rt.schema_id JOIN sys.columns rc ON rc.object_id=fc.referenced_object_id AND rc.column_id=fc.referenced_column_id WHERE f.parent_object_id="+oid+" ORDER BY f.name,fc.constraint_column_id");QMap<QString,int> fks;for(auto row:r.rows){auto name=row[0].toString();if(!fks.contains(name)){TableObject o;o.kind=TableObjectKind::ForeignKey;o.name=o.originalName=name;o.referenceSchema=row[2].toString();o.referenceTable=row[3].toString();o.onDelete=row[5].toString().replace('_',' ');o.onUpdate=row[6].toString().replace('_',' ');o.enabled=!row[7].toBool();fks[name]=d.objects.size();d.objects<<o;}auto& o=d.objects[fks[name]];o.columns<<row[1].toString();o.referenceColumns<<row[4].toString();}
        r=q("SELECT name,definition,is_disabled FROM sys.check_constraints WHERE parent_object_id="+oid+" ORDER BY name");for(auto row:r.rows){TableObject o;o.kind=TableObjectKind::Check;o.name=o.originalName=row[0].toString();o.expression=row[1].toString();o.enabled=!row[2].toBool();d.objects<<o;}
        r=q("SELECT name,OBJECT_DEFINITION(object_id),is_disabled FROM sys.triggers WHERE parent_id="+oid+" ORDER BY name");for(auto row:r.rows){TableObject o;o.kind=TableObjectKind::Trigger;o.name=o.originalName=row[0].toString();o.sql=row[1].toString();o.enabled=!row[2].toBool();if(o.sql.isEmpty())fail("触发器定义不可见，请确认 VIEW DEFINITION 权限");d.objects<<o;}
    }else if(usesOracleSql(k) || k==K::YashanDb){
        const bool yashan = k == K::YashanDb;
        auto where=" WHERE owner="+l(d.node.schema)+" AND table_name="+l(d.node.object);auto r=q("SELECT comments FROM all_tab_comments"+where);if(!r.rows.isEmpty())d.comment=r.rows[0][0].toString();r=q("SELECT column_name,comments FROM all_col_comments"+where);for(auto row:r.rows)for(auto& c:d.columns)if(c.name==row[0].toString())c.comment=row[1].toString();r = q((yashan ? "SELECT tablespace_name,partitioned,table_type FROM all_tables" :
            k == K::OceanBaseOracle ? "SELECT tablespace_name,partitioned FROM all_tables" :
            "SELECT tablespace_name FROM all_tables") + where);
        if (!r.rows.isEmpty()) {
            d.tablespace = r.rows[0][0].toString();
            if (k == K::OceanBaseOracle || yashan)
                d.node.tableProperties["partitionedTable"] = QStringList{"YES","Y"}.contains(r.rows[0].value(1).toString());
            if (yashan) {
                d.engine = r.rows[0].value(2).toString();
                if (d.engine == "HEAP" || d.engine == "LSC")
                    d.rawSql = q("SELECT SYS.DBMS_METADATA.GET_DDL('TABLE'," + l(d.node.object) + "," +
                        l(d.node.schema) + ") FROM dual").rows.value(0).value(0).toString().trimmed();
            }
        }
        r=q("SELECT c.constraint_name,c.constraint_type,c.search_condition,c.status,c.deferrable,c.deferred,c.validated"+QString(yashan?",c.generated":"")+" FROM all_constraints c WHERE c.owner="+l(d.node.schema)+" AND c.table_name="+l(d.node.object)+" ORDER BY c.constraint_name");for(auto row:r.rows){auto type=row[1].toString();if(type=="P"){d.primaryKeyName=row[0].toString();continue;}if(type!="U" && type!="R" && type!="C")continue;TableObject o;o.name=o.originalName=row[0].toString();o.enabled=row[3].toString()=="ENABLED";o.deferrable=row[4].toString()=="DEFERRABLE";o.initiallyDeferred=row[5].toString()=="DEFERRED";
            if(type=="C"){o.kind=TableObjectKind::Check;o.expression=row[2].toString();if((o.name.startsWith("SYS_C") || (yashan && row[7].toString()=="GENERATED NAME")) && o.expression.contains(QRegularExpression("^\"[^\"]+\" IS NOT NULL$",QRegularExpression::CaseInsensitiveOption)))continue;if(o.expression.isEmpty())o.protectedReason="检查约束定义不可见，请使用 SQL 修改";}
            else {auto fields=q("SELECT column_name FROM all_cons_columns WHERE owner="+l(d.node.schema)+" AND constraint_name="+l(o.name)+" ORDER BY position");for(auto f:fields.rows)o.columns<<f[0].toString();if(type=="U"){o.kind=TableObjectKind::Index;o.unique=o.constraint=true;o.expression=formatIdentifierList(o.columns,k);}else{o.kind=TableObjectKind::ForeignKey;auto refs=q("SELECT r.owner,r.table_name,rc.column_name,c.delete_rule"+QString(yashan?",c.update_rule":"")+" FROM all_constraints c JOIN all_constraints r ON r.owner=c.r_owner AND r.constraint_name=c.r_constraint_name JOIN all_cons_columns rc ON rc.owner=r.owner AND rc.constraint_name=r.constraint_name WHERE c.owner="+l(d.node.schema)+" AND c.constraint_name="+l(o.name)+" ORDER BY rc.position");for(auto f:refs.rows){o.referenceSchema=f[0].toString();o.referenceTable=f[1].toString();o.referenceColumns<<f[2].toString();o.onDelete=f[3].toString();
                    if(o.onDelete=="")o.onDelete="NO ACTION";
                    if(yashan && !f[4].toString().isEmpty()) o.onUpdate=f[4].toString();
                }
                if(o.columns.isEmpty() || o.columns.size()!=o.referenceColumns.size())
                    o.protectedReason="外键目标不可见，请使用 SQL 修改";
            }
            if(o.columns.isEmpty())o.protectedReason="约束字段不可见，请使用 SQL 修改";
        }
        if ((k==K::OceanBaseOracle || yashan) && o.enabled && row[6].toString()=="NOT VALIDATED")
            o.protectedReason="请通过 SQL 修改尚未验证的约束";
        d.objects<<o;}
        if (k==K::OceanBaseOracle || yashan) {
            r=q("SELECT i.owner,i.index_name,i.uniqueness,i.index_type,c.column_name,c.descend,"
                "i.partitioned,i.visibility,i.status,i.tablespace_name "
                "FROM all_indexes i LEFT JOIN all_ind_columns c ON c.index_owner=i.owner AND "
                "c.index_name=i.index_name AND c.table_owner=i.table_owner AND c.table_name=i.table_name "
                "WHERE i.table_owner="+l(d.node.schema)+" AND i.table_name="+l(d.node.object)+
                " AND NOT EXISTS(SELECT 1 FROM all_constraints x WHERE x.index_owner=i.owner AND "
                "x.index_name=i.index_name AND x.constraint_type IN ('P','U')) "
                "ORDER BY i.owner,i.index_name,c.column_position");
            QMap<QPair<QString,QString>,int> indexes;
            for (const auto& row : r.rows) {
                const auto owner=row[0].toString(), name=row[1].toString();
                const auto key=qMakePair(owner,name);
                if (!indexes.contains(key)) {
                    TableObject object;
                    object.name=object.originalName=owner==d.node.schema ? name : owner+"."+name;
                    object.unique=row[2].toString()=="UNIQUE";
                    object.method=row[3].toString();
                    object.tablespace=row.value(9).toString();
                    if (owner!=d.node.schema || (object.method!="NORMAL" && !object.method.isEmpty()) ||
                        QStringList{"YES","Y"}.contains(row[6].toString()) || row[7].toString()=="INVISIBLE" || row[8].toString()=="UNUSABLE")
                        object.protectedReason="请通过 SQL 修改特殊、不可用或跨 Schema 的索引";
                    indexes[key]=d.objects.size();
                    d.objects << object;
                }
                auto& object=d.objects[indexes[key]];
                if (row[4].isNull()) {
                    object.protectedReason="索引列不可见，请使用 SQL 修改";
                    continue;
                }
                if (!object.expression.isEmpty()) object.expression+=", ";
                object.expression+=quoteIdentifier(row[4].toString(),k)+(row[5].toString()=="DESC"?" DESC":"");
            }
            r=q("SELECT owner,trigger_name,status FROM all_triggers WHERE table_owner="+l(d.node.schema)+
                " AND table_name="+l(d.node.object)+" ORDER BY owner,trigger_name");
            for (const auto& row : r.rows) {
                TableObject object;
                object.kind=TableObjectKind::Trigger;
                object.name=object.originalName=row[1].toString();
                object.enabled=row[2].toString()=="ENABLED";
                auto trigger=d.node;
                trigger.kind="trigger";
                trigger.schema=row[0].toString();
                trigger.object=object.name;
                trigger.key=d.node.object;
                try {
                    object.sql=readTriggerDefinition(db,p,trigger,cancel).sql;
                } catch (const std::runtime_error&) {
                    if (cancel->load()) throw;
                    object.protectedReason="完整触发器定义不可见，请使用触发器编辑器";
                }
                if (trigger.schema!=d.node.schema)
                    object.protectedReason="请通过 SQL 修改跨 Schema 的触发器";
                d.objects << object;
            }
        } else {
            r=q("SELECT i.owner,i.index_name,i.uniqueness,i.tablespace_name,i.index_type,i.partitioned,i.status "
                "FROM all_indexes i WHERE i.table_owner="+l(d.node.schema)+" AND i.table_name="+l(d.node.object)+
                " AND NOT EXISTS(SELECT 1 FROM all_constraints c WHERE c.index_owner=i.owner AND c.index_name=i.index_name)"
                " ORDER BY i.owner,i.index_name");
            for (const auto& row : r.rows) {
                const auto owner = row[0].toString(), indexName = row[1].toString();
                TableObject index;
                index.name = index.originalName = indexName;
                index.unique = row[2].toString() == "UNIQUE";
                index.tablespace = row[3].toString();
                index.tablespaceMovable = owner == d.node.schema && row[4].toString() == "NORMAL" &&
                    row[5].toString() == "NO" && row[6].toString() == "VALID";
                if (owner != d.node.schema) {
                    index.name = index.originalName = owner + "." + indexName;
                    index.protectedReason = "请通过 SQL 管理跨 Schema 的索引";
                } else {
                    const auto ddl = q("SELECT DBMS_METADATA.GET_DDL('INDEX',"+l(indexName)+","+l(owner)+") FROM dual");
                    if (ddl.rows.isEmpty()) fail("索引定义不可见");
                    parseIndex(index, ddl.rows[0][0].toString(), k);
                }
                d.objects << index;
            }
            r=q("SELECT trigger_name,status FROM all_triggers WHERE table_owner="+l(d.node.schema)+" AND table_name="+l(d.node.object)+" ORDER BY trigger_name");for(auto row:r.rows){TableObject o;o.kind=TableObjectKind::Trigger;o.name=o.originalName=row[0].toString();o.enabled=row[1].toString()=="ENABLED";auto ddl=q("SELECT DBMS_METADATA.GET_DDL('TRIGGER',"+l(o.name)+","+l(d.node.schema)+") FROM dual");if(ddl.rows.isEmpty())fail("触发器定义不可见");o.sql=ddl.rows[0][0].toString();d.objects<<o;}
        }
    }
    d.detailsLoaded=true;
}
}
