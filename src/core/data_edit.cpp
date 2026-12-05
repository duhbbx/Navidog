#include "navidog/data_edit.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/sql.hpp"
#include <algorithm>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <stdexcept>
namespace navidog {
namespace {
using K=DatabaseKind;
bool mysqlEditing(K kind) {
    return kind == K::MySQL || kind == K::MariaDB || kind == K::TiDB;
}
bool usesDriverEditTransaction(K kind) {
    return kind == K::Firebird || kind == K::H2 || kind == K::Db2 || kind == K::Dameng || kind == K::OpenGauss;
}
bool explicitNullsLast(K kind) {
    return kind == K::DuckDb || kind == K::H2 || kind == K::Db2 || kind == K::Dameng || kind == K::OpenGauss;
}
[[noreturn]] void fail(QString message){throw std::runtime_error(message.toStdString());}
bool isNull(const QVariant& v){return !v.isValid() || v.isNull();}
QString bind(QVector<QVariant>& args,const QVariant& value,K k) {
    args << value;
    if (k == K::ClickHouse)
        return QString("{ndg_b%1:String}").arg(args.size());
    if (k == K::SQLServer || k == K::Trino || usesDriverEditTransaction(k))
        return "?";
    return ((usesNativePostgres(k) || k == K::DuckDb) ? "$" :k==K::Oracle?":":"?")+QString::number(args.size());
}
QString bindColumn(QVector<QVariant>& args,const QVariant& value,K k,const TableColumn& column){
    auto marker=bind(args,value,k);
    if (k == K::ClickHouse) {
        // ClickHouse accepts a constant type name as a separate argument.
        const auto type = bind(args, column.type, k);
        return "CAST(" + marker + ", " + type + ")";
    }
    if (k == K::Trino) {
        static const QRegularExpression scalarType(
            R"(^(tinyint|smallint|integer|bigint|real|double|boolean|date|decimal\([0-9]{1,2},\s*[0-9]{1,2}\)|(?:varchar|char)(?:\([0-9]{1,7}\))?|(?:time|timestamp)(?:\([0-9]{1,2}\))?(?: with time zone)?)$)");
        if (!scalarType.match(column.type).hasMatch())
            fail("此列类型不支持按值比较，请使用自定义 WHERE");
        return "CAST(" + marker + " AS " + column.type + ")";
    }
    if(k!=K::Oracle || isNull(value))return marker;
    const auto type=column.type.toUpper();
    if(type=="DATE")return "TO_DATE("+marker+", 'YYYY-MM-DD HH24:MI:SS')";
    if(type.startsWith("TIMESTAMP")){if(type.contains("WITH TIME ZONE"))return "TO_TIMESTAMP_TZ("+marker+", 'YYYY-MM-DD HH24:MI:SS.FF9 TZH:TZM')";return "TO_TIMESTAMP("+marker+", 'YYYY-MM-DD HH24:MI:SS.FF9')";}
    return marker;
}
QueryResult check(Database& db,const QString& sql,const QVector<QVariant>& args,const Cancellation& cancel,QueryLimits limits={}) {
    if(cancel->load())fail("操作已停止");auto r=db.executeBound(sql,args,limits,cancel);if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);return r;
}
QString dataIdentifier(QString name, K kind) {
    if (kind == K::ClickHouse) {
        name.replace("\\", "\\\\").replace("`", "\\`");
        return "`" + name + "`";
    }
    return quoteIdentifier(name, kind);
}
QStringList names(const TableDefinition& d, K kind) {
    QStringList result;
    for (const auto& column : d.columns)
        result << dataIdentifier(column.name, kind);
    return result;
}
QString analyticalDataName(const CatalogNode& node, K kind) {
    QStringList parts;
    if (!node.database.isEmpty())
        parts << dataIdentifier(node.database, kind);
    if (kind == K::Trino && !node.schema.isEmpty())
        parts << dataIdentifier(node.schema, kind);
    parts << dataIdentifier(node.object, kind);
    return parts.join('.');
}
TableDefinition readAnalyticalDataTable(Database& db, const ConnectionProfile& profile,
                                        CatalogNode node, const Cancellation& cancel) {
    const auto kind = profile.driver;
    if (node.database.isEmpty())
        node.database = profile.database;
    if (kind == K::ClickHouse && node.database.isEmpty())
        node.database = "default";
    const auto target = analyticalDataName(node, kind);
    const auto metadata = check(db, (kind == K::ClickHouse ? "DESCRIBE TABLE " : "SHOW COLUMNS FROM ") + target,
                                {}, cancel, {4096, 4 * 1024 * 1024, 16384});
    TableDefinition definition;
    definition.exists = true;
    definition.node = std::move(node);
    if (metadata.truncated || metadata.cellTruncated || metadata.rows.isEmpty())
        fail("未完整读取到表字段，请确认表存在且账号具有查看权限");
    for (const auto& row : metadata.rows) {
        TableColumn column;
        column.name = column.originalName = row.value(0).toString();
        column.type = row.value(1).toString();
        column.nullable = kind != K::ClickHouse || column.type.contains("Nullable(");
        if (column.name.isEmpty() || column.name.contains(QChar(0)) || column.type.isEmpty())
            fail("字段目录包含无效名称或类型");
        definition.columns << column;
    }
    return definition;
}
QString keyWhere(const TableDefinition& d,const QVector<QVariant>& original,QVector<QVariant>& args,K k) {
    if(original.size()!=d.columns.size())fail("原始行不完整");QStringList clauses;
    for(auto index:primaryKeyColumns(d)){if(isNull(original[index]))fail("主键含 NULL，无法唯一定位记录");clauses<<quoteIdentifier(d.columns[index].name,k)+" = "+bindColumn(args,original[index],k,d.columns[index]);}
    if(clauses.isEmpty())fail("没有主键，无法写入记录");return clauses.join(" AND ");
}
bool equalValue(const QVariant& a,const QVariant& b){if(isNull(a) || isNull(b))return isNull(a)&&isNull(b);return a.userType()==b.userType() && a==b;}

int dataColumn(const TableDefinition& schema, const QString& name) {
    for (int i = 0; i < schema.columns.size(); ++i)
        if (schema.columns[i].name == name)
            return i;
    fail(QString("字段“%1”已不存在，请检查筛选与排序").arg(name));
}

struct DataOrder {
    int column;
    bool descending;
};

QVector<DataOrder> resolveOrder(const TableDefinition& schema, const DataPageRequest& request,
                                const QVector<int>& keys) {
    if (request.order.size() > maxDataSortTerms)
        fail("排序字段数量超出上限");
    QVector<DataOrder> order;
    QSet<int> seen;
    for (const auto& sort : request.order) {
        const auto column = dataColumn(schema, sort.column);
        if (seen.contains(column))
            fail("同一字段只能参加一次排序");
        seen.insert(column);
        order << DataOrder{column, sort.descending};
    }
    if (order.isEmpty()) {
        if (request.sortColumn < -1 || request.sortColumn >= schema.columns.size())
            fail("排序字段无效");
        if (request.sortColumn >= 0) {
            seen.insert(request.sortColumn);
            order << DataOrder{request.sortColumn, request.descending};
        }
    }
    const bool defaultDescending = order.isEmpty() && request.descending;
    for (const auto key : keys)
        if (!seen.contains(key))
            order << DataOrder{key, defaultDescending};
    return order;
}

QString filterPredicate(const QString& column, const TableColumn& info, DataFilter condition,
                        const QVariant& value, QVector<QVariant>& args, K kind) {
    QString comparison;
    switch (condition) {
    case DataFilter::Equal: comparison = " = "; break;
    case DataFilter::NotEqual: comparison = " <> "; break;
    case DataFilter::Less: comparison = " < "; break;
    case DataFilter::Greater: comparison = " > "; break;
    case DataFilter::AtMost: comparison = " <= "; break;
    case DataFilter::AtLeast: comparison = " >= "; break;
    case DataFilter::IsNull: return column + " IS NULL";
    case DataFilter::IsNotNull: return column + " IS NOT NULL";
    case DataFilter::Contains:
    case DataFilter::StartsWith: {
        if (kind == K::ClickHouse) {
            const auto text = bind(args, value.toString(), kind);
            return condition == DataFilter::Contains ? "position(toString(" + column + "), " + text + ") > 0"
                                                     : "startsWith(toString(" + column + "), " + text + ")";
        }
        auto pattern = value.toString();
        pattern.replace("!", "!!").replace("%", "!%").replace("_", "!_");
        if (kind == K::SQLServer)
            pattern.replace("[", "![");
        if (condition == DataFilter::Contains)
            pattern.prepend('%');
        pattern.append('%');
        const QString type = mysqlEditing(kind) ? "CHAR" : kind == K::Oracle ? "VARCHAR2(4000)"
            : kind == K::SQLServer ? "NVARCHAR(MAX)" : kind == K::Firebird ? "VARCHAR(8191)"
            : kind == K::Db2 ? "VARCHAR(32672)" : kind == K::Dameng ? "VARCHAR(4000)"
            : kind == K::H2 || kind == K::Trino ? "VARCHAR" : "TEXT";
        return "CAST(" + column + " AS " + type + ") LIKE " + bind(args, pattern, kind) + " ESCAPE '!'";
    }
    default: fail("筛选方式无效");
    }
    return column + comparison + bindColumn(args, value, kind, info);
}

QString mysqlEditRestriction(Database& db, const ConnectionProfile& profile, const CatalogNode& table,
                             const Cancellation& cancel) {
    const auto schema = table.database.isEmpty() ? profile.database : table.database;
    const auto storage = check(db, "SELECT engine, table_type FROM information_schema.tables "
        "WHERE table_schema=?1 AND table_name=?2", {schema, table.object}, cancel);
    if (storage.rows.size() != 1 || storage.rows[0][1].toString() != "BASE TABLE" ||
        storage.rows[0][0].toString().compare("InnoDB", Qt::CaseInsensitive) != 0)
        return "当前表不支持事务编辑";
    const auto definition = db.execute("SHOW CREATE TABLE " + tableQualifiedName(profile, table),
                                       {1, 16384, 4096}, cancel);
    if (definition.cancelled)
        fail("操作已停止");
    if (!definition.error.isEmpty())
        return "无法验证当前表是否支持事务编辑";
    // INFORMATION_SCHEMA can still resolve the persistent table if a
    // connection initialization script shadows it with a temporary table.
    if (definition.rows.size() != 1 ||
        !definition.rows.front().value(1).toString().startsWith("CREATE TABLE ", Qt::CaseInsensitive))
        return "仅普通持久表支持事务编辑";
    return {};
}

QString sqlServerEditRestriction(Database& db, const QString& table, const Cancellation& cancel) {
    const auto triggers = check(db,
        "SELECT COUNT(*) FROM sys.triggers WHERE parent_id=OBJECT_ID(?) "
        "AND is_disabled=0 AND is_instead_of_trigger=1", {table}, cancel);
    if (triggers.rows.value(0).value(0).toInt() > 0)
        return "包含 INSTEAD OF 触发器的表请通过 SQL 修改";
    if (db.serverVersion().section('.', 0, 0).toInt() >= 12) {
        const auto storage = check(db,
            "SELECT is_memory_optimized FROM sys.tables WHERE object_id=OBJECT_ID(?)", {table}, cancel);
        if (storage.rows.value(0).value(0).toBool())
            return "内存优化表请通过 SQL 修改";
    }
    return {};
}

QString firebirdEditRestriction(Database& db, const QString& name, const Cancellation& cancel) {
    const auto result = check(db, "SELECT COALESCE(RDB$RELATION_TYPE,0), COALESCE(RDB$SYSTEM_FLAG,0) "
        "FROM RDB$RELATIONS WHERE RDB$RELATION_NAME=?", {name}, cancel);
    if (result.rows.size() != 1)
        return "未能确认 Firebird 表的存储类型";
    if (result.rows[0].value(0).toInt() != 0 || result.rows[0].value(1).toInt() != 0)
        return "仅普通持久表支持事务编辑";
    return {};
}

QString h2EditRestriction(Database& db, const CatalogNode& table, const Cancellation& cancel) {
    const auto result = check(db, "SELECT STORAGE_TYPE FROM INFORMATION_SCHEMA.TABLES "
        "WHERE TABLE_SCHEMA=? AND TABLE_NAME=?", {table.schema, table.object}, cancel);
    const auto storage = result.rows.value(0).value(0).toString();
    if (result.rows.size() != 1 || (storage != "MEMORY" && storage != "CACHED"))
        return "仅 H2 本地存储的普通表支持事务编辑";
    return {};
}

QString driverEditRestriction(Database& db, K kind, const CatalogNode& table, const Cancellation& cancel) {
    if (kind == K::Firebird)
        return firebirdEditRestriction(db, table.object, cancel);
    if (kind == K::H2)
        return h2EditRestriction(db, table, cancel);
    if (kind == K::OpenGauss) {
        const auto storage = check(db,
            "SELECT COALESCE(array_to_string(c.reloptions, ','), '') "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=? AND c.relname=? AND c.relkind='r' AND c.relpersistence IN ('p','u') "
            "AND n.nspname NOT IN ('pg_catalog','information_schema')", {table.schema, table.object}, cancel);
        const auto options = storage.rows.value(0).value(0).toString().split(',');
        if (storage.rows.size() != 1 || std::any_of(options.cbegin(), options.cend(), [](const auto& option) {
                return option.startsWith("orientation=") && option != "orientation=row";
            }))
            return "仅 openGauss 持久行存表支持事务编辑";
        return {};
    }
    const auto query = kind == K::Db2
        ? "SELECT COUNT(*) FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=? AND TYPE='T' AND OWNERTYPE<>'S'"
        : "SELECT COUNT(*) FROM ALL_TABLES WHERE OWNER=? AND TABLE_NAME=? AND TEMPORARY='N' AND TABLESPACE_NAME IS NOT NULL";
    const auto result = check(db, query, {table.schema, table.object}, cancel);
    return result.rows.value(0).value(0).toInt() == 1 ? QString{} : QString("仅普通持久表支持事务编辑");
}

void driverEditTransaction(Database& db, TransactionAction action, const Cancellation& cancel) {
    const auto result = db.transaction(action, cancel);
    if (result.cancelled)
        fail("操作已停止");
    if (!result.error.isEmpty())
        fail(result.error);
}

void finishEditTransaction(Database& db, K kind, TransactionAction action, const Cancellation& cancel) {
    if (usesDriverEditTransaction(kind))
        driverEditTransaction(db, action, cancel);
    else
        check(db, action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK", {}, cancel);
}

QString sqlServerPageSql(const QStringList& columns, const QString& from, const QStringList& order,
                         int offset, int fetch) {
    const auto fields = columns.join(", ");
    if (!offset) {
        return QString("SELECT TOP (%1) ").arg(fetch) + fields + from +
            (order.isEmpty() ? QString{} : QString(" ORDER BY ") + order.join(", "));
    }
    // ROW_NUMBER also supports SQL Server 2008, where OFFSET / FETCH is unavailable.
    QString alias = "__navidog_page_row";
    while (std::any_of(columns.cbegin(), columns.cend(), [&](const auto& column) {
        return column.compare(quoteIdentifier(alias, K::SQLServer), Qt::CaseInsensitive) == 0;
    })) {
        alias += "_";
    }
    alias = quoteIdentifier(alias, K::SQLServer);
    const auto ordering = order.isEmpty() ? QString("(SELECT NULL)") : order.join(", ");
    return "SELECT " + fields + " FROM (SELECT " + fields + ", ROW_NUMBER() OVER (ORDER BY " +
        ordering + ") AS " + alias + from + ") AS page_rows WHERE " + alias + " > " +
        QString::number(offset) + " AND " + alias + " <= " + QString::number(offset + fetch) +
        " ORDER BY " + alias;
}
}
QString dataWhereExpression(DatabaseKind kind, const QString& input) {
    const auto bytes = input.trimmed().toUtf8();
    if (bytes.isEmpty() || bytes.size() > 4096 || bytes.contains('\0'))
        fail("请输入一条不超过 4096 字节的 WHERE 条件");
    const auto dialect = scriptDialect(kind);
    if (dialect == sql::Dialect::MySQL && bytes.contains('\\'))
        fail("自定义条件中的引号请使用 SQL 双单引号转义");
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto lexed = sql::lex(source, dialect);
    if (!lexed.diagnostics.empty() || lexed.tokens.empty())
        fail("WHERE 条件中的引号或表达式不完整");
    const auto tokenText = [&](const auto& token) {
        return QString::fromUtf8(bytes.constData() + token.begin, int(token.end - token.begin));
    };
    const auto& first = lexed.tokens.front();
    const bool leadingWhere = first.kind == sql::TokenKind::Word &&
        tokenText(first).compare("WHERE", Qt::CaseInsensitive) == 0;
    const auto offset = leadingWhere ? first.end : 0;
    static const QSet<QString> statementWords{
        "SELECT", "WITH", "UNION", "INTERSECT", "EXCEPT", "INTO", "OUTFILE", "DUMPFILE",
        "INSERT", "UPDATE", "DELETE", "MERGE", "RETURNING", "CREATE", "ALTER", "DROP", "TRUNCATE",
        "COMMIT", "ROLLBACK", "CALL", "EXEC", "EXECUTE", "GRANT", "REVOKE", "SET", "VALUES"
    };
    int depth = 0;
    for (std::size_t i = leadingWhere ? 1 : 0; i < lexed.tokens.size(); ++i) {
        const auto& token = lexed.tokens[i];
        const auto word = tokenText(token);
        if (token.kind == sql::TokenKind::Comment ||
            (token.kind == sql::TokenKind::Word && statementWords.contains(word.toUpper())))
            fail("自定义 WHERE 只接受一条条件表达式");
        if (token.kind != sql::TokenKind::Symbol)
            continue;
        if (word == ";" || word == "?" || word == ":" || word == "$" || word == "@")
            fail("WHERE 条件不能包含语句分隔符或参数占位符");
        if (word == "(") ++depth;
        if (word == ")" && --depth < 0) fail("WHERE 条件中的括号未配对");
    }
    const auto expression = QString::fromUtf8(bytes.constData() + offset, int(bytes.size() - offset)).trimmed();
    if (depth != 0 || expression.isEmpty())
        fail("WHERE 条件不完整");
    return expression;
}

bool supportsDataEditing(DatabaseKind kind) {
    return kind == K::SQLite || kind == K::DuckDb || usesNativePostgres(kind) ||
        mysqlEditing(kind) || kind == K::Oracle || kind == K::SQLServer || usesDriverEditTransaction(kind);
}
bool supportsDataBrowsing(DatabaseKind kind) {
    return supportsDataEditing(kind) || kind == K::ClickHouse || kind == K::Trino;
}
QVector<int> primaryKeyColumns(const TableDefinition& d){QVector<int> out;for(int i=0;i<d.columns.size();++i)if(d.columns[i].primaryKey)out<<i;std::stable_sort(out.begin(),out.end(),[&](int a,int b){return d.columns[a].primaryKey<d.columns[b].primaryKey;});return out;}
QVector<int> dataPageCursorColumns(const TableDefinition& schema, const DataPageRequest& request) {
    const auto keys = primaryKeyColumns(schema);
    if (keys.isEmpty())
        return {};
    QVector<int> columns;
    try {
        for (const auto& ordering : resolveOrder(schema, request, keys))
            columns << ordering.column;
    } catch (const std::runtime_error&) {
        columns.clear();
    }
    return columns;
}

struct DataPageReader::Cache {
    ConnectionProfile profile;
    std::unique_ptr<Database> database;
    TableDefinition schema;
    CatalogNode requestedNode;
    QString editRestriction;
    QElapsedTimer lastRead, schemaAge;
};

DataPageReader::DataPageReader() : cache_(std::make_unique<Cache>()) {}
DataPageReader::~DataPageReader() = default;

void DataPageReader::invalidate(const QString &profileId, const QString &database, bool disconnect) {
    if (cache_->profile.id != profileId ||
        (!database.isEmpty() && database != cache_->profile.database &&
         database != cache_->requestedNode.database && database != cache_->schema.node.database))
        return;
    cache_->schemaAge.invalidate();
    if (disconnect)
        cache_->database.reset();
}

DataPageResult readDataPage(const ConnectionProfile &profile, const DataPageRequest &request,
                            const Cancellation &cancel) {
    return DataPageReader().read(profile, request, cancel);
}

DataPageResult DataPageReader::read(const ConnectionProfile& p,const DataPageRequest& request,const Cancellation& cancel) {
    DataPageResult out;out.request=request;
    try {
        if(!supportsDataBrowsing(p.driver))fail("此引擎暂使用查询预览");
        if(request.node.kind!="table" && request.node.kind!="view" && request.node.kind!="materializedView")
            fail("请选择表或视图");
        if(request.pageSize<1 || request.pageSize>1000 || request.offset<0 || request.offset>1000000000)fail("分页范围无效");
        if (cancel->load()) { out.cancelled = true; return out; }
        auto &cached = *cache_;
        const bool reusable = !p.http.enabled && p.advanced.maxSessions == 0 &&
            p.advanced.initialSql.trimmed().isEmpty();
        if (!reusable || !cached.database || !(cached.profile == p) ||
            cached.lastRead.hasExpired(60000) || !cached.database->healthy()) {
            cached.database.reset();
            cached.schemaAge.invalidate();
            cached.database = connectDatabase(p);
            cached.profile = p;
        }
        auto *db = cached.database.get();
        const auto cleanup = qScopeGuard([&] {
            cached.lastRead.start();
            if (!reusable || cancel->load() || !db->healthy())
                cached.database.reset();
        });
        const auto k = p.driver;
        const bool analytical = k == K::ClickHouse || k == K::Trino;
        const auto &node = request.node;
        const auto &old = cached.requestedNode;
        if (request.refreshSchema || !cached.schemaAge.isValid() || cached.schemaAge.hasExpired(30000) ||
            old.database != node.database || old.schema != node.schema || old.object != node.object ||
            old.kind != node.kind) {
            cached.schemaAge.invalidate();
            auto definition = analytical ? readAnalyticalDataTable(*db, p, node, cancel)
                                         : readTableDefinition(*db, p, node, cancel, false);
            if (k == K::DuckDb && !node.database.isEmpty() &&
                node.database != p.database && node.database != definition.node.database)
                fail("该表不在当前 DuckDB Catalog 中");
            QString restriction;
            if (mysqlEditing(k) && node.kind == "table") {
                restriction = mysqlEditRestriction(*db, p, definition.node, cancel);
            } else if (k == K::SQLServer && node.kind == "table") {
                restriction = sqlServerEditRestriction(*db, tableQualifiedName(p, node), cancel);
            } else if (usesDriverEditTransaction(k) && node.kind == "table") {
                restriction = driverEditRestriction(*db, k, definition.node, cancel);
            }
            cached.schema = std::move(definition);
            cached.requestedNode = node;
            cached.editRestriction = std::move(restriction);
            cached.schemaAge.start();
        }
        out.request.refreshSchema = false;
        out.schema = cached.schema;
        const auto columns = names(out.schema, k);
        const auto keys = primaryKeyColumns(out.schema);
        QVector<QVariant> args;
        QStringList predicates;
        const bool versioned=usesNativePostgres(k) && !isDistributedPostgres(k) && request.node.kind=="table";
        auto select=columns;if(versioned)select<<"xmin::text";
        if (request.filters.size() > maxDataFilterTerms)
            fail("筛选条件数量超出上限");
        if (!request.filterExpression.isEmpty()) {
            predicates << "(" + dataWhereExpression(k, request.filterExpression) + ")";
        } else if (!request.filters.isEmpty()) {
            QStringList filters;
            for (const auto& filter : request.filters) {
                const auto field = dataColumn(out.schema, filter.column);
                filters << filterPredicate(columns[field], out.schema.columns[field],
                                           filter.operation, filter.value, args, k);
            }
            predicates << "(" + filters.join(request.matchAny ? " OR " : " AND ") + ")";
        } else if (request.filter != DataFilter::None) {
            const int field = request.filterColumn;
            if (field < 0 || field >= columns.size())
                fail("筛选字段无效");
            predicates << filterPredicate(columns[field], out.schema.columns[field],
                                          request.filter, request.filterValue, args, k);
        }
        const auto sort = resolveOrder(out.schema, request, keys);
        out.keyset = !keys.isEmpty() && !request.afterKey.isEmpty();
        if (out.keyset) {
            if (request.afterKey.size() != sort.size())
                fail("分页游标无效");
            QStringList alternatives;
            for (int i = 0; i < sort.size(); ++i) {
                QStringList terms;
                for (int j = 0; j <= i; ++j) {
                    const auto [key, descending] = sort[j];
                    const auto &column = columns[key];
                    const auto &value = request.afterKey[j];
                    const bool nullableSort = !keys.contains(key) && out.schema.columns[key].nullable;
                    const bool nullsLast = nullableSort && (explicitNullsLast(k) ||
                        (usesNativePostgres(k) || k == K::Oracle ? !descending : descending));
                    if (isNull(value)) {
                        if (!nullableSort)
                            fail("分页主键不能为 NULL");
                        if (j < i)
                            terms << column + " IS NULL";
                        else
                            terms << (nullsLast ? QString("1=0") : column + " IS NOT NULL");
                        continue;
                    }
                    auto compare = column + (j < i ? " = " : descending ? " < " : " > ") +
                        bindColumn(args, value, k, out.schema.columns[key]);
                    if (j == i && nullsLast)
                        compare = "(" + compare + " OR " + column + " IS NULL)";
                    terms << compare;
                }
                alternatives << "(" + terms.join(" AND ") + ")";
            }
            predicates << "(" + alternatives.join(" OR ") + ")";
        }
        QStringList order;
        for (const auto& [field, descending] : sort) {
            QString term = columns[field] + (descending ? " DESC" : " ASC");
            if (explicitNullsLast(k))
                term += " NULLS LAST";
            order << term;
        }
        auto from = " FROM " + (analytical ? analyticalDataName(out.schema.node, k)
                                           : tableQualifiedName(p, out.schema.node));
        if (!predicates.isEmpty())
            from += " WHERE " + predicates.join(" AND ");
        auto sql = "SELECT " + select.join(", ") + from;
        if (!order.isEmpty())
            sql += " ORDER BY " + order.join(", ");
        bool oracleOffset=false;
        if (k == K::SQLServer) {
            sql = sqlServerPageSql(columns, from, order, out.keyset ? 0 : request.offset,
                                   request.pageSize + 1);
        } else if (k == K::Firebird) {
            const auto offset = out.keyset ? 0 : request.offset;
            sql += QString(" ROWS %1 TO %2").arg(offset + 1).arg(offset + request.pageSize + 1);
        } else if (k == K::Db2) {
            if (!out.keyset && request.offset)
                sql += QString(" OFFSET %1 ROWS").arg(request.offset);
            sql += QString(" FETCH FIRST %1 ROWS ONLY").arg(request.pageSize + 1);
        } else if (analytical) {
            if (k == K::Trino && request.offset)
                sql += QString(" OFFSET %1 ROWS").arg(request.offset);
            sql += QString(" LIMIT %1").arg(request.pageSize + 1);
            if (k == K::ClickHouse && request.offset)
                sql += QString(" OFFSET %1").arg(request.offset);
        } else if(k==K::Oracle || k==K::Dameng){
            const auto offset=out.keyset?0:request.offset;auto upper=bind(args,offset+request.pageSize+1,k);
            if (offset) {
                QString alias = "__NAVIDOG_PAGE_ROW";
                while (columns.contains(quoteIdentifier(alias, k)))
                    alias += "_";
                alias = quoteIdentifier(alias, k);
                const auto lower = bind(args, offset, k);
                sql = "SELECT * FROM (SELECT q.*, ROWNUM " + alias + " FROM (" + sql +
                    ") q WHERE ROWNUM <= " + upper + ") WHERE " + alias + " > " + lower + " ORDER BY " + alias;
                oracleOffset = true;
            }
            else sql="SELECT * FROM ("+sql+") WHERE ROWNUM <= "+upper;
        } else {
            sql += " LIMIT " + bind(args, request.pageSize + 1, k);
            if (!out.keyset && request.offset)
                sql += " OFFSET " + bind(args, request.offset, k);
        }
        QueryLimits limits;limits.maxRows=request.pageSize+1;out.result=check(*db,sql,args,cancel,limits);if(oracleOffset){out.result.columns.removeLast();if(!out.result.columnTypes.isEmpty())out.result.columnTypes.removeLast();for(auto& row:out.result.rows)row.removeLast();}
        out.hasMore=out.result.rows.size()>request.pageSize || out.result.truncated;
        if(out.result.rows.size()>request.pageSize)out.result.rows.removeLast();
        if(versioned){out.result.columns.removeLast();if(!out.result.columnTypes.isEmpty())out.result.columnTypes.removeLast();for(auto& row:out.result.rows){out.versions<<row.takeLast().toString();}}
        else out.versions.resize(out.result.rows.size());
        const bool editing = supportsDataEditing(k);
        out.editable = editing && cached.editRestriction.isEmpty() && !p.http.enabled && !p.readOnly &&
            request.node.kind == "table" && !keys.isEmpty() && !out.result.cellTruncated && !out.result.truncated;
        if (!editing) out.readOnlyReason = "此数据库的数据页仅供查看";
        else if (!cached.editRestriction.isEmpty()) out.readOnlyReason = cached.editRestriction;
        else if (p.http.enabled) out.readOnlyReason = "HTTP 隧道仅支持读取；数据编辑请使用直连或 SSH";
        else if (p.readOnly) out.readOnlyReason = "只读连接";
        else if (request.node.kind != "table") out.readOnlyReason = "视图仅供查看";
        else if (keys.isEmpty()) out.readOnlyReason = "未找到主键，数据只读";
        else if (out.result.cellTruncated || out.result.truncated)
            out.readOnlyReason = "结果有截断，数据只读；请缩小每页行数";
        for(const auto& row:out.result.rows)for(int key:keys)if(isNull(row[key])){out.editable=false;out.readOnlyReason="主键含 NULL，当前页只读";}
    }catch(const std::exception& e){
        cache_->schemaAge.invalidate();
        out.error=QString::fromUtf8(e.what());
        out.cancelled=cancel->load();
    }
    return out;
}
DataCommitResult commitDataChanges(const ConnectionProfile& p,const TableDefinition& schema,const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult out;std::unique_ptr<Database> db;bool transaction=false,committing=false;
    try {
        if(p.http.enabled)fail("HTTP 隧道不支持跨请求事务，请使用直连或 SSH 提交编辑");
        if(p.readOnly || !supportsDataEditing(p.driver) || schema.node.kind!="table" || primaryKeyColumns(schema).isEmpty())fail("当前表不允许数据写入");
        if(changes.size()>1000)fail("每次最多提交 1000 行");if(changes.isEmpty())return out;
        db=connectDatabase(p);
        const bool sqlServer = p.driver == K::SQLServer;
        const auto table = tableQualifiedName(p, schema.node);
        if (sqlServer) {
            auto restriction = sqlServerEditRestriction(*db, table, cancel);
            if (!restriction.isEmpty())
                fail(restriction);
            check(*db, "SET LOCK_TIMEOUT 5000", {}, cancel);
            check(*db, "BEGIN TRANSACTION", {}, cancel);
            transaction = true;
            check(*db, "CREATE TABLE #navidog_edit_rows (operation_no INT NOT NULL PRIMARY KEY)", {}, cancel);
        } else if (usesDriverEditTransaction(p.driver)) {
            if (p.driver == K::H2)
                check(*db, "SET LOCK_TIMEOUT 5000", {}, cancel);
            else if (p.driver == K::Db2)
                check(*db, "SET CURRENT LOCK TIMEOUT = 5", {}, cancel);
            driverEditTransaction(*db, TransactionAction::Begin, cancel);
            transaction = true;
            const auto restriction = driverEditRestriction(*db, p.driver, schema.node, cancel);
            if (!restriction.isEmpty())
                fail(restriction);
            if (p.driver == K::OpenGauss)
                check(*db, "LOCK TABLE " + table + " IN ROW EXCLUSIVE MODE NOWAIT", {}, cancel);
        } else {
            if (mysqlEditing(p.driver)) {
                check(*db, "SET SESSION innodb_lock_wait_timeout=5", {}, cancel);
                if (p.driver != K::TiDB)
                    check(*db, "SET TRANSACTION ISOLATION LEVEL READ COMMITTED", {}, cancel);
            }
            if(p.driver==K::Oracle){db->setAutoCommit(false);check(*db,"SET TRANSACTION ISOLATION LEVEL READ COMMITTED",{},cancel);transaction=true;check(*db,"LOCK TABLE "+table+" IN ROW EXCLUSIVE MODE NOWAIT",{},cancel);}
            else {
                const QString begin = p.driver == K::SQLite ? "BEGIN IMMEDIATE"
                    : p.driver == K::TiDB ? "BEGIN PESSIMISTIC"
                    : mysqlEditing(p.driver) ? "START TRANSACTION"
                    : (p.driver == K::DuckDb || isDistributedPostgres(p.driver)) ? "BEGIN"
                    : "BEGIN ISOLATION LEVEL READ COMMITTED";
                check(*db, begin, {}, cancel);
                transaction = true;
            }
        }
        if (mysqlEditing(p.driver)) {
            check(*db, "SELECT 1 FROM " + table + " LIMIT 0", {}, cancel);
            const auto restriction = mysqlEditRestriction(*db, p, schema.node, cancel);
            if (!restriction.isEmpty())
                fail(restriction);
        }
        const auto currentSchema = readTableDefinition(*db, p, schema.node, cancel, false);
        if (currentSchema.columns != schema.columns ||
            (p.driver == K::DuckDb && currentSchema.node.database != schema.node.database))
            fail("表结构已改变，请重新加载后编辑");
        const auto cols=names(schema,p.driver);qint64 bytes=0;
        int writes = 0;
        const bool versioned = usesNativePostgres(p.driver) && !isDistributedPostgres(p.driver);
        for(auto change:changes) {
            if(change.state==DataRowState::Clean)continue;
            if(change.values.size()!=schema.columns.size())fail("待提交行不完整");
            for(auto value:change.values){auto size=value.userType()==QMetaType::QByteArray?value.toByteArray().size():value.toString().size()*2;bytes+=size;if(size>131072 || bytes>32*1024*1024)fail("编辑内容超出提交上限");}
            auto touched=change.touched.values();std::sort(touched.begin(),touched.end());
            for(int index:touched)if(index<0 || index>=schema.columns.size() || (!schema.columns[index].protectedReason.isEmpty() || !schema.columns[index].generatedExpression.isEmpty()))fail("不能修改生成 / 标识字段或无效字段");
            if(change.state!=DataRowState::Inserted && !versioned) {
                QVector<QVariant> args;
                auto where = keyWhere(schema,change.original,args,p.driver);
                const auto lock = sqlServer ? " WITH (UPDLOCK, HOLDLOCK)" : "";
                const QString rowLock = (p.driver == K::Oracle || p.driver == K::Dameng || p.driver == K::OpenGauss)
                    ? " FOR UPDATE NOWAIT" : p.driver == K::Firebird ? " WITH LOCK" : p.driver == K::Db2 ? " WITH RS USE AND KEEP UPDATE LOCKS"
                    : (usesNativePostgres(p.driver) || mysqlEditing(p.driver) || p.driver == K::H2) ? " FOR UPDATE" : "";
                auto sql = "SELECT " + cols.join(", ") + " FROM " + table + lock + " WHERE " + where + rowLock;
                QueryLimits limit;limit.maxRows=2;auto current=check(*db,sql,args,cancel,limit);
                if(current.truncated || current.cellTruncated || current.rows.size()!=1)fail("记录已被删除或无法唯一定位；本批修改未提交");
                if(current.rows[0].size()!=change.original.size())fail("原始行不完整");
                for(int i=0;i<current.rows[0].size();++i)
                    if(!equalValue(current.rows[0][i],change.original[i]))
                        fail("记录已被其他会话修改；请重新加载后核对");
            }
            QVector<QVariant> args;QString sql;
            const auto output = sqlServer
                ? QString(" OUTPUT %1 INTO #navidog_edit_rows").arg(writes + 1) : QString{};
            if(change.state==DataRowState::Inserted) {
                QStringList fields,values;for(int index:touched){fields<<cols[index];values<<bindColumn(args,change.values[index],p.driver,schema.columns[index]);}
                if (fields.isEmpty() && (p.driver == K::Oracle || p.driver == K::Dameng || p.driver == K::Db2)) {
                    for (int i = 0; i < schema.columns.size(); ++i) {
                        const auto& column = schema.columns[i];
                        if (column.protectedReason.isEmpty() && column.generatedExpression.isEmpty()) {
                            fields << cols[i];
                            values << "DEFAULT";
                            break;
                        }
                    }
                    if (fields.isEmpty())
                        fail("当前表没有可填写的普通字段");
                }
                sql = "INSERT INTO " + table;
                if (fields.isEmpty())
                    sql += output + (mysqlEditing(p.driver) ? " () VALUES ()" : " DEFAULT VALUES");
                else
                    sql += " (" + fields.join(", ") + ")" + output + " VALUES (" + values.join(", ") + ")";
            } else if(change.state==DataRowState::Modified) {
                if(touched.isEmpty())continue;QStringList fields;for(int index:touched)fields<<cols[index]+" = "+bindColumn(args,change.values[index],p.driver,schema.columns[index]);
                sql="UPDATE "+table+" SET "+fields.join(", ")+output+" WHERE "+keyWhere(schema,change.original,args,p.driver);
            } else if(change.state==DataRowState::Deleted)sql="DELETE FROM "+table+output+" WHERE "+keyWhere(schema,change.original,args,p.driver);
            else fail("行状态无效");
            // PostgreSQL tests the row version in the same statement that takes
            // the row lock. A concurrent update produces a zero-row write and
            // the entire transaction is rolled back.
            if (versioned && change.state != DataRowState::Inserted) {
                if (change.version.isEmpty())
                    fail("缺少行版本；请重新加载后核对");
                sql += " AND xmin::text = " + bind(args, change.version, p.driver);
            }
            if (sqlServer) {
                const auto result = db->executeDefinition(sql, {}, cancel, args);
                if (result.cancelled || cancel->load())
                    fail("操作已停止");
                if (!result.error.isEmpty())
                    fail(result.error);
            } else if (const auto result = check(*db,sql,args,cancel); result.affectedRows!=1) {
                if (versioned && change.state != DataRowState::Inserted && result.affectedRows == 0)
                    fail("记录已被其他会话删除或修改；请重新加载后核对");
                fail("写入影响行数不是 1；本批修改已取消");
            }
            ++writes;
            if(change.state==DataRowState::Inserted)++out.inserted;else if(change.state==DataRowState::Modified)++out.updated;else ++out.deleted;
        }
        if (sqlServer) {
            // Triggers and NOCOUNT can change the ODBC row count. The output
            // table's primary key ensures each write contributes at most one row.
            const auto counted = check(*db, "SELECT COUNT_BIG(*) FROM #navidog_edit_rows", {}, cancel);
            if (counted.rows.size() != 1 || counted.rows.first().value(0).toInt() != writes)
                fail("SQL Server 未能确认每次写入恰好影响一行；本批修改已取消");
        }
        committing=true;finishEditTransaction(*db,p.driver,TransactionAction::Commit,cancel);transaction=false;
    } catch(const std::exception& e) {
        out.error=QString::fromUtf8(e.what());out.cancelled=cancel->load();
        if(transaction && db){try{finishEditTransaction(*db,p.driver,TransactionAction::Rollback,cancellation());out.rolledBack=true;}catch(...){db.reset();if(!committing)out.rolledBack=true;}}
        out.commitUnknown=committing && !out.rolledBack;out.inserted=out.updated=out.deleted=0;
    }
    return out;
}
}
