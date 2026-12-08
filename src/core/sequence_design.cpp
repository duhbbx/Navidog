#include "quesail/informix.hpp"
#include "quesail/sequence_design.hpp"
#include "dolt_catalog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sqlserver_dependency_drop.hpp"
#include <QVersionNumber>
#include "quesail/database_sql.hpp"
#include "quesail/native_wire_profiles.hpp"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
enum class Family {
    None,
    Postgres,
    Oracle,
    SqlServer,
    Maria,
    TiDB,
    H2,
    Db2,
    Duck,
    Firebird,
    Informix,
    Hana,
    Vertica,
    Snowflake,
    Phoenix,
    Spanner,
    Databend,
    Transwarp,
    Standard,
    Xugu,
    OceanMySql,
    TdSql,
    Golden,
    Great,
    PolarX,
    PolarEngine,
    Hsql,
    Derby
};

[[noreturn]] void fail(const QString &s) {
    throw std::runtime_error(s.toStdString());
}

Family family(K k) {
    switch (k) {
    case K::PostgreSQL:
    case K::CustomPostgres:
    case K::PolarDbPostgres:
    case K::TimescaleDb:
    case K::CockroachDb:
    case K::YugabyteDb:
    case K::Cloudberry:
    case K::OpenTenBase:
    case K::Kingbase:
    case K::UxDb:
    case K::GaussDb:
    case K::OpenGauss:
    case K::GBase8c:
    case K::KwDb:
    case K::HighGo:
    case K::Vastbase:
    case K::Doltgres:
        return Family::Postgres;
    case K::Oracle:
    case K::OceanBaseOracle:
    case K::Dameng:
    case K::YashanDb:
    case K::SunDb:
        return Family::Oracle;
    case K::SQLServer:
        return Family::SqlServer;
    case K::MariaDB:
        return Family::Maria;
    case K::TiDB:
        return Family::TiDB;
    case K::H2:
    case K::H2Legacy:
        return Family::H2;
    case K::Db2:
        return Family::Db2;
    case K::DuckDb:
        return Family::Duck;
    case K::Firebird:
        return Family::Firebird;
    case K::Informix:
    case K::GBase8s:
        return Family::Informix;
    case K::SapHana:
        return Family::Hana;
    case K::Vertica:
        return Family::Vertica;
    case K::Snowflake:
        return Family::Snowflake;
    case K::Phoenix:
        return Family::Phoenix;
    case K::Spanner:
    case K::SpannerPostgres:
        return Family::Spanner;
    case K::Databend:
        return Family::Databend;
    case K::Inceptor:
    case K::ArgoDb:
        return Family::Transwarp;
    case K::Oscar:
        return Family::Standard;
    case K::XuguDb:
        return Family::Xugu;
    case K::OceanBase:
        return Family::OceanMySql;
    case K::TdSql:
        return Family::TdSql;
    case K::GoldenDb:
        return Family::Golden;
    case K::GreatSql:
        return Family::Great;
    case K::PolarDbX:
        return Family::PolarX;
    case K::PolarDbXStandard:
        return Family::PolarEngine;
    case K::HsqlDb:
        return Family::Hsql;
    case K::Derby:
        return Family::Derby;
    default:
        return Family::None;
    }
}
bool databaseScope(K k) {
    const auto f = family(k);
    return f == Family::Maria || f == Family::TiDB || f == Family::OceanMySql ||
           f == Family::TdSql || f == Family::Golden ||
           f == Family::Transwarp || f == Family::Great ||
           f == Family::PolarX || f == Family::PolarEngine;
}
bool globalScope(K k) { return k == K::Databend || k == K::Firebird; }
bool supportsSequenceTypeClause(const ConnectionProfile &profile) {
    const auto k = profile.driver;
    const auto f = family(k);
    return (f == Family::Postgres || f == Family::H2 || f == Family::SqlServer ||
            f == Family::Db2 || f == Family::Hsql || f == Family::Derby) &&
           k != K::OpenGauss && k != K::GaussDb && k != K::GBase8c &&
           (k != K::HighGo || compilerServerVersions(profile).postgresMajor != 9);
}
QString scope(const ConnectionProfile &p, const CatalogNode &n) {
    return databaseScope(p.driver) ? (!n.database.isEmpty() ? n.database
                                      : !n.schema.isEmpty() ? n.schema
                                                            : p.database)
                                   : n.schema;
}
sql::Dialect dialect(K k) {
    if (family(k) == Family::Postgres)
        return sql::Dialect::PostgreSQL;
    if (family(k) == Family::Oracle)
        return sql::Dialect::Oracle;
    if (databaseScope(k) || k == K::Databend || k == K::Spanner)
        return sql::Dialect::MySQL;
    return scriptDialect(k);
}
QString quote(const QString &s, K k) {
    if (s.isEmpty() || s.contains(QChar(0)) || s.size() > 1024)
        fail("序列标识符为空、过长或包含空字符");
    auto value = s;
    if (databaseScope(k) || k == K::Databend || k == K::Spanner)
        return '`' + value.replace("`", "``") + '`';
    if (k == K::SQLServer)
        return '[' + value.replace("]", "]]") + ']';
    return '"' + value.replace("\"", "\"\"") + '"';
}
QString literal(QString s, K k) {
    if (s.contains(QChar(0)))
        fail("序列标识符包含空字符");
    if (databaseScope(k) || k == K::Databend)
        return s.isEmpty()
                   ? "''"
                   : "CONVERT(X'" + QString::fromLatin1(s.toUtf8().toHex()) +
                         "' USING utf8mb4)";
    if (family(k) == Family::Postgres)
        s.replace("\\", "\\\\");
    s.replace("'", "''");
    return (family(k) == Family::Postgres ? "E'"
            : k == K::SQLServer           ? "N'"
                                          : "'") +
           s + "'";
}
QString command(const ConnectionProfile &p, const char *verb) {
    return QString::fromLatin1(verb) +
           (p.driver == K::TdSql ? " TDSQL_SEQUENCE " : " SEQUENCE ");
}
QueryResult read(Database &db, const QString &statement,
                 const Cancellation &cancel, int count = 2) {
    if (cancel->load())
        fail("操作已停止");
    auto r = db.executeDefinition(statement, {count, 4 * 1024 * 1024, 65536},
                                  cancel);
    if (r.cancelled || cancel->load())
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
    if (r.truncated || r.cellTruncated)
        fail("序列目录超过读取上限，请缩小范围后重试");
    return r;
}
CatalogNode resolvedSequenceNode(Database &db, const ConnectionProfile &p,
                                 const CatalogNode &n,
                                 const Cancellation &cancel) {
    if (p.driver == K::PolarDbX) {
        const auto result =
            read(db, "SELECT DATABASE() AS database_name", cancel, 1);
        const auto current = result.rows.size() == 1
                                 ? result.rows[0].value(0).toString()
                                 : QString{};
        if (current.isEmpty() || current != scope(p, n))
            fail("序列所属数据库与当前会话不一致，请重新选择目标数据库");
    }
    if (p.driver != K::XuguDb)
        return n;
    if (cancel->load())
        fail("操作已停止");
    const auto result = db.jdbcMetadata(JdbcMetadata::CurrentCatalog, {}, {},
                                        {1, 8192, 1024}, cancel);
    if (result.cancelled || cancel->load())
        fail("操作已停止");
    if (!result.error.isEmpty())
        fail(result.error);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1)
        fail("无法完整读取当前数据库名称");
    const auto current = result.rows.value(0).value(0).toString();
    if (current.isEmpty() || (!n.database.isEmpty() && n.database != current))
        fail("无法确认序列所属数据库，请重新打开当前连接的 Schema");
    auto out = n;
    out.database = current;
    return out;
}
QString field(const QueryResult &r, const QVector<QVariant> &row,
              const QStringList &names, bool trim = true) {
    for (const auto &name : names)
        for (int i = 0; i < r.columns.size(); ++i)
            if (QString(r.columns[i])
                        .remove(' ')
                        .remove('_')
                        .remove('-')
                        .compare(
                            QString(name).remove(' ').remove('_').remove('-'),
                            Qt::CaseInsensitive) == 0 &&
                row.value(i).isValid() && !row.value(i).isNull())
                return trim ? row.value(i).toString().trimmed()
                            : row.value(i).toString();
    return {};
}
QString number(const QString &s) {
    // Sequence values can exceed JS/double and even signed 64-bit limits.
    static const QRegularExpression integer("^[+-]?[0-9]{1,128}$");
    if (!integer.match(s).hasMatch())
        fail("服务器返回了无效的序列数值");
    return s;
}
QString boolean(QString s) {
    s = s.toUpper();
    if (QStringList{"Y", "YES", "TRUE", "T", "1"}.contains(s))
        return "true";
    if (QStringList{"N", "NO", "FALSE", "F", "0"}.contains(s))
        return "false";
    if (!s.isEmpty())
        fail("服务器返回了无效的序列开关值");
    return {};
}
void validateNode(const ConnectionProfile &p, const CatalogNode &n) {
    if (!supportsSequences(p.driver) || n.kind != "sequence")
        fail("此连接不支持独立序列对象");
    quote(n.object, p.driver);
    if (!globalScope(p.driver) && !isSpanner(p.driver) &&
        p.driver != K::Phoenix && scope(p, n).isEmpty())
        fail("请从带有数据库或 Schema 的序列目录选择对象");
    if (p.driver == K::SQLServer &&
        (p.version == DatabaseVersion::SQLServer2008 ||
         (p.version == DatabaseVersion::Auto &&
          p.detectedVersion == DatabaseVersion::SQLServer2008)))
        fail("SQL Server 2012 起才支持序列对象");
}
void writable(const ConnectionProfile &p, const CatalogNode &n) {
    validateNode(p, n);
    if (p.readOnly || p.http.enabled)
        fail("序列修改需要可写的直连或 SSH 连接");
    const auto s = scope(p, n).toLower();
    if (s == "information_schema" || s == "pg_catalog" || s.startsWith("pg_") ||
        s == "sys" || s == "system" || s == "mysql" || s == "oceanbase" ||
        s == "performance_schema" ||
        (p.driver == K::HsqlDb && s == "system_lobs"))
        fail("此菜单只操作用户序列");
}

struct Target {
    int begin = 0, end = 0;
    QString verb;
    QStringList names;
    QString sequenceType;
};
Target target(const QString &text, K k) {
    const auto bytes = text.toUtf8();
    const auto parsed =
        sql::lex(std::string_view(bytes.constData(), bytes.size()), dialect(k));
    if (!parsed.diagnostics.empty())
        fail(QString::fromStdString(parsed.diagnostics.front().message));
    QVector<sql::Token> tokens;
    for (const auto &t : parsed.tokens)
        if (t.kind != sql::TokenKind::Comment)
            tokens << t;
    const auto word = [&](int i) {
        const auto &t = tokens[i];
        return QString::fromUtf8(bytes.mid(t.begin, t.end - t.begin));
    };
    if (tokens.size() < 3)
        fail("请输入完整的 CREATE SEQUENCE 或 ALTER SEQUENCE 语句");
    Target out;
    out.verb = word(0).toUpper();
    if (out.verb != "CREATE" && out.verb != "ALTER")
        fail("序列编辑器只保存 CREATE SEQUENCE 或 ALTER SEQUENCE");
    int i = 1;
    if (k == K::PolarDbX && out.verb == "CREATE" &&
        QStringList{"NEW", "SIMPLE", "GROUP", "TIME"}.contains(
            word(i).toUpper())) {
        out.sequenceType = word(i).toUpper();
        ++i;
    }
    if (word(i).compare(k == K::TdSql ? "TDSQL_SEQUENCE" : "SEQUENCE",
                        Qt::CaseInsensitive) != 0)
        fail("序列编辑器只保存序列；不允许替换或重建已有序列");
    ++i;
    if (i >= tokens.size())
        fail("序列名称不完整");
    out.begin = int(tokens[i].begin);
    for (;;) {
        if (i >= tokens.size())
            fail("序列名称不完整");
        const auto &t = tokens[i];
        auto name = word(i);
        if (t.kind == sql::TokenKind::Identifier) {
            const auto mark = name.left(1);
            name = name.mid(1, name.size() - 2);
            name.replace(mark == "[" ? "]]" : mark + mark,
                         mark == "[" ? "]" : mark);
        } else if (t.kind == sql::TokenKind::Word) {
            if (family(k) == Family::Postgres)
                name = name.toLower();
            else if (family(k) == Family::Oracle || family(k) == Family::H2 ||
                     family(k) == Family::Db2 ||
                     family(k) == Family::Firebird ||
                     family(k) == Family::Hana || family(k) == Family::Hsql ||
                     family(k) == Family::Derby ||
                     family(k) == Family::Snowflake)
                name = name.toUpper();
        } else
            fail("序列名称无效");
        quote(name, k);
        out.names << name;
        out.end = int(t.end);
        ++i;
        if (i >= tokens.size() || word(i) != ".")
            break;
        if (out.names.size() >= 3)
            fail("序列名称层级过多");
        ++i;
    }
    // A second statement, including one hidden behind a comment, must never
    // execute through the designer. The server validates dialect-specific
    // options.
    std::string error;
    if (!sql::isSingleStatement(
            std::string_view(bytes.constData(), bytes.size()), dialect(k),
            error))
        fail("序列编辑器一次只能保存一条语句：" +
             QString::fromStdString(error));
    for (; i < tokens.size(); ++i) {
        if (tokens[i].kind != sql::TokenKind::Word)
            continue;
        const auto w = word(i).toUpper();
        if (QStringList{"RENAME", "OWNER", "OWNED", "SCHEMA", "CREATE", "DROP",
                        "GRANT", "REVOKE", "CHANGE"}
                .contains(w))
            fail("序列编辑器只修改序列参数；重命名和依赖管理请使用相应操作");
    }
    return out;
}
QJsonObject parameters(const ConnectionProfile &p, const QueryResult &r,
                       const QVector<QVariant> &row) {
    QJsonObject out;
    const QList<QPair<QString, QStringList>> numeric{
        {"start",
         {"start_value", "start_val", "start_with", "start_number",
          "initial_value", "RDB$INITIAL_VALUE", "start"}},
        {"increment",
         {"increment", "increment_by", "inc_val", "step", "step_val",
          "RDB$GENERATOR_INCREMENT"}},
        {"min",
         {"minimum_value", "min_value", "min_val", "minvalue", "minimum"}},
        {"max",
         {"maximum_value", "max_value", "max_val", "maxvalue", "maximum"}},
        {"cache",
         {"cache_size", "cache_value", "cache_val", "cache", "cache_num"}},
    };
    for (const auto &item : numeric) {
        // GreatSQL START_WITH is the next cache allocation boundary, and can
        // advance on NEXTVAL. It is not an immutable initial-start parameter.
        if (p.driver == K::GreatSql && item.first == "start")
            continue;
        const auto value = field(r, row, item.second);
        if (!value.isEmpty() && !(p.driver == K::PolarDbX && value == "N/A"))
            out[item.first] = number(value);
    }
    auto cycleValue = field(r, row,
                            {"cycle_option", "cycle_flag", "is_cycled", "cycle",
                             "is_cycling", "is_cycle"});
    if (p.driver == K::PolarDbX && cycleValue == "N/A")
        cycleValue.clear();
    const auto cycle = boolean(cycleValue);
    if (!cycle.isEmpty())
        out["cycle"] = cycle;
    const auto order = boolean(field(
        r, row, {"order_flag", "is_ordered", "ordered", "is_order", "order"}));
    if (!order.isEmpty())
        out["order"] = order;
    if (p.driver == K::PolarDbX) {
        const auto type = field(r, row, {"type"}).toUpper();
        if (!QStringList{"NEW", "SIMPLE", "GROUP", "TIME"}.contains(type))
            fail("无法识别此序列的类型，请核对服务器版本");
        out["sequenceType"] = type;
        for (const auto &key :
             QStringList{"unit_count", "unit_index", "inner_step"}) {
            const auto value = field(r, row, {key});
            if (!value.isEmpty() && value != "N/A")
                out[key] = number(value);
        }
    }
    if (p.driver == K::PolarDbXStandard) {
        for (const auto &key :
             QStringList{"start", "increment", "min", "max", "cache", "cycle"})
            if (!out.contains(key))
                fail("无法完整读取 Sequence Engine 参数，请核对服务器版本");
        out["sequenceType"] = out["increment"] == "0" ? "TIMESTAMP" : "NUMBER";
    }
    if (p.driver == K::SQLServer &&
        boolean(field(r, row, {"is_cached"})) == "false")
        out["cache"] = "0";
    if (p.driver == K::Oracle) {
        for (const auto &item :
             QVector<QPair<QString, QString>>{{"scale", "scale_flag"},
                                              {"extend", "extend_flag"},
                                              {"shard", "sharded_flag"},
                                              {"session", "session_flag"},
                                              {"keep", "keep_value"}}) {
            const auto value = boolean(field(r, row, {item.second}));
            if (!value.isEmpty())
                out[item.first] = value;
        }
    }
    auto type = field(r, row, {"data_type"}).toUpper();
    if (type == "INT2")
        type = "SMALLINT";
    else if (type == "INT4")
        type = "INTEGER";
    else if (type == "INT8")
        type = "BIGINT";
    if (type == "NUMERIC" || type == "DECIMAL") {
        const auto precision =
            field(r, row, {"numeric_precision", "precision"});
        if (QRegularExpression("^[0-9]{1,3}$").match(precision).hasMatch())
            type += '(' + precision + ",0)";
    }
    static const QRegularExpression integerType(
        "^(SMALLINT|INTEGER|INT|BIGINT|TINYINT|NUMERIC\\([0-9]{1,3}, "
        "?0\\)|DECIMAL\\([0-9]{1,3}, ?0\\))$");
    if (integerType.match(type).hasMatch())
        out["type"] = type;
    return out;
}
QString options(const ConnectionProfile &p, const QJsonObject &params,
                bool alter, bool explicitChanges = false) {
    const auto f = family(p.driver);
    QStringList out;
    const auto add = [&](const char *key, const char *clause) {
        const auto value = params[QLatin1String(key)].toString();
        if (!value.isEmpty())
            out << QString::fromLatin1(clause) + number(value);
    };
    if (f == Family::PolarEngine && params["sequenceType"] == "TIMESTAMP") {
        add("cache", "CACHE ");
        out << "TIMESTAMP";
        return "\n  " + out.join("\n  ");
    }
    if (f == Family::PolarX) {
        const auto type = params["sequenceType"].toString("SIMPLE");
        if (type == "TIME")
            return {};
        if (!alter)
            add("start", "START WITH ");
        if (type == "GROUP") {
            if (!alter && params.contains("unit_count") &&
                params.contains("unit_index"))
                out << "UNIT COUNT " + number(params["unit_count"].toString()) +
                           " INDEX " + number(params["unit_index"].toString());
        } else {
            add("increment", "INCREMENT BY ");
            add("max", "MAXVALUE ");
            if (params.contains("cycle"))
                out << (params["cycle"] == "true" ? "CYCLE" : "NOCYCLE");
        }
        return out.isEmpty() ? QString{} : "\n  " + out.join("\n  ");
    }
    if (!alter && params.contains("type") && supportsSequenceTypeClause(p))
        out << "AS " + params["type"].toString();
    if (!alter)
        add("start", f == Family::Databend ? "START = " : "START WITH ");
    add("increment", f == Family::Databend ? "INCREMENT = " : "INCREMENT BY ");
    // Oracle can reject even an unchanged MINVALUE before the first NEXTVAL
    // (the internal current value is below MINVALUE). Repeating special flags
    // is also edition-dependent. ALTER leaves all omitted parameters intact.
    if (alter && !explicitChanges &&
        (p.driver == K::Oracle || p.driver == K::GreatSql))
        return out.isEmpty() ? QString{} : "\n  " + out.join("\n  ");
    if (f != Family::Firebird && f != Family::Databend &&
        f != Family::Snowflake) {
        add("min", "MINVALUE ");
        add("max", "MAXVALUE ");
    }
    if (f != Family::Firebird && f != Family::Duck && f != Family::Databend &&
        f != Family::Snowflake && f != Family::Hsql && f != Family::Derby) {
        const auto cache = params["cache"].toString();
        if (!cache.isEmpty()) {
            if (cache == "0")
                out << (f == Family::Oracle || f == Family::Maria ||
                                f == Family::TiDB || f == Family::OceanMySql ||
                                f == Family::Informix ||
                                f == Family::Transwarp || f == Family::Great ||
                                f == Family::PolarEngine || f == Family::TdSql
                            ? "NOCACHE"
                            : "NO CACHE");
            else
                out << "CACHE " + number(cache);
        }
    }
    if (f != Family::Firebird && f != Family::Databend &&
        f != Family::Snowflake && params.contains("cycle")) {
        const bool compact = f == Family::Oracle || f == Family::Maria ||
                             f == Family::TiDB || f == Family::OceanMySql ||
                             f == Family::Informix || f == Family::Transwarp ||
                             f == Family::Xugu || f == Family::Great ||
                             f == Family::PolarEngine || f == Family::TdSql;
        out << (params["cycle"] == "true" ? "CYCLE"
                : compact                 ? "NOCYCLE"
                                          : "NO CYCLE");
    }
    if ((f == Family::Oracle || f == Family::Snowflake || f == Family::Db2 ||
         f == Family::Informix || f == Family::Great) &&
        params.contains("order"))
        out << (params["order"] == "true" ? "ORDER"
                : f == Family::Db2        ? "NO ORDER"
                                          : "NOORDER");
    if (p.driver == K::Oracle) {
        for (const auto &key : QStringList{"scale", "shard"}) {
            // A false catalog flag does not establish that this edition can
            // execute its NO... clause (Oracle Free rejects NOSHARD).
            if (params[key] != "true")
                continue;
            auto clause = key.toUpper();
            if (params.contains("extend"))
                clause += params["extend"] == "true" ? " EXTEND" : " NOEXTEND";
            out << clause;
        }
        if (params["session"] == "true")
            out << "SESSION";
        if (params["keep"] == "true")
            out << "KEEP";
    }
    if (p.driver == K::TdSql) {
        for (auto &clause : out) {
            for (const auto &keyword :
                 QStringList{"INCREMENT", "MINVALUE", "MAXVALUE", "NOMINVALUE",
                             "NOMAXVALUE", "CACHE", "NOCACHE", "NOCYCLE", "CYCLE"})
                if (clause == keyword || clause.startsWith(keyword + " ")) {
                    clause.prepend("TDSQL_");
                    break;
                }
        }
    }
    return out.isEmpty() ? QString{} : "\n  " + out.join("\n  ");
}
} // namespace

bool supportsSequences(K k) { return family(k) != Family::None; }
void verifySequenceSessionScope(Database &db, const ConnectionProfile &p,
                                const CatalogNode &n,
                                const Cancellation &cancel) {
    if (p.driver == K::PolarDbX)
        resolvedSequenceNode(db, p, n, cancel);
}
bool supportsSequences(const ConnectionProfile &p) {
    if (p.driver == K::PolarDbXStandard) {
        const auto version = QVersionNumber::fromString(p.serverVersion);
        return version.isNull() || version >= QVersionNumber(8,0);
    }
    return supportsSequences(p.driver) &&
           !(p.driver == K::SQLServer &&
             (p.version == DatabaseVersion::SQLServer2008 ||
              ((p.version == DatabaseVersion::Auto ||
                p.version == DatabaseVersion::Unknown) &&
               p.detectedVersion == DatabaseVersion::SQLServer2008)));
}
bool supportsSequenceAlter(K k) {
    return supportsSequences(k) && k != K::DuckDb && k != K::Databend &&
           k != K::Phoenix &&
           k != K::Derby && k != K::PolarDbXStandard;
}
bool supportsSequenceRename(K k) {
    if (usesInformixObjectCatalog(k) || k==K::Oscar || k==K::HsqlDb) return true;
    if (k == K::GaussDb || k == K::GBase8c || k == K::Doltgres)
        return false;
    const auto f = family(k);
    return f == Family::Postgres || f == Family::Maria || f == Family::TiDB || f == Family::PolarX ||
           f == Family::PolarEngine || usesOracleSql(k) || k == K::SQLServer ||
           k == K::Vertica || k == K::Dameng || f == Family::Snowflake;
}
bool supportsSequenceCascade(K k) {
    return family(k) == Family::Postgres || k == K::DuckDb || k == K::HsqlDb || k == K::SQLServer || k==K::Oscar || k==K::XuguDb;
}
bool sequenceFolderParent(const ConnectionProfile &p, const CatalogNode &n) {
    if (!supportsSequences(p))
        return false;
    if (p.driver == K::SQLServer &&
        (p.version == DatabaseVersion::SQLServer2008 ||
         (p.version == DatabaseVersion::Auto &&
          p.detectedVersion == DatabaseVersion::SQLServer2008)))
        return false;
    return n.kind == (p.driver == K::Databend                 ? "connection"
                      : family(p.driver) == Family::Transwarp ? "schema"
                      : databaseScope(p.driver) || globalScope(p.driver)
                          ? "database"
                          : "schema");
}
QString sequenceQualifiedName(const ConnectionProfile &p,
                              const CatalogNode &n) {
    QStringList parts;
    if (!globalScope(p.driver) && p.driver != K::PolarDbX &&
        !scope(p, n).isEmpty())
        parts << quote(scope(p, n), p.driver);
    if (p.driver == K::Snowflake && !n.database.isEmpty())
        parts.prepend(quote(n.database, p.driver));
    parts << quote(n.object, p.driver);
    return parts.join('.');
}
QString sequenceListSql(const ConnectionProfile &p, const CatalogNode &n) {
    const auto s = literal(scope(p, n), p.driver);
    if (p.driver == K::Doltgres)
        return "SELECT c.relname AS sequence_name FROM pg_class c JOIN "
               "pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind='S' AND "
               "n.nspname=" +
               s + " ORDER BY c.relname";
    switch (family(p.driver)) {
    case Family::PolarEngine:
        return "SELECT table_name AS sequence_name FROM "
               "information_schema.tables "
               "WHERE table_schema=" +
               s + " AND engine='Sequence' ORDER BY table_name";
    case Family::Derby:
        return "SELECT q.SEQUENCENAME AS sequence_name FROM SYS.SYSSEQUENCES q "
               "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=q.SCHEMAID WHERE "
               "s.SCHEMANAME=" +
               s + " ORDER BY q.SEQUENCENAME";
    case Family::Great:
        return "SELECT name AS sequence_name FROM information_schema.sequences "
               "WHERE db=" +
               s + " ORDER BY name";
    case Family::PolarX:
        return "SHOW SEQUENCES";
    case Family::Postgres:
    case Family::H2:
    case Family::Hsql:
    case Family::Standard:
    case Family::Spanner:
        return "SELECT sequence_name FROM information_schema.sequences WHERE "
               "sequence_schema=" +
               s + " ORDER BY sequence_name";
    case Family::Snowflake:
        return "SELECT sequence_name FROM " +
               (n.database.isEmpty() ? QString{}
                                     : quote(n.database, p.driver) + ".") +
               "information_schema.sequences WHERE sequence_schema=" + s +
               " ORDER BY sequence_name";
    case Family::Oracle:
        return "SELECT sequence_name FROM all_sequences WHERE sequence_owner=" +
               s + " ORDER BY sequence_name";
    case Family::OceanMySql:
        return "SELECT sequence_name FROM oceanbase.DBA_SEQUENCES WHERE "
               "sequence_owner=" +
               s + " ORDER BY sequence_name";
    case Family::SqlServer:
        return "SELECT q.name FROM sys.sequences q JOIN sys.schemas s ON "
               "s.schema_id=q.schema_id WHERE s.name=" +
               s + " ORDER BY q.name";
    case Family::Maria:
        return "SELECT table_name FROM information_schema.tables WHERE "
               "table_schema=" +
               s + " AND table_type='SEQUENCE' ORDER BY table_name";
    case Family::TiDB:
        return "SELECT sequence_name FROM information_schema.sequences WHERE "
               "sequence_schema=" +
               s + " ORDER BY sequence_name";
    case Family::Db2:
        return "SELECT seqname FROM syscat.sequences WHERE seqschema=" + s +
               " AND seqtype='S' ORDER BY seqname";
    case Family::Duck:
        return "SELECT sequence_name FROM duckdb_sequences() WHERE "
               "database_name=current_database() AND schema_name=" +
               s + " ORDER BY sequence_name";
    case Family::Firebird:
        return "SELECT TRIM(TRAILING FROM RDB$GENERATOR_NAME) FROM "
               "RDB$GENERATORS WHERE "
               "COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY 1";
    case Family::Informix:
        return "SELECT t.tabname FROM syssequences q JOIN systables t ON "
               "t.tabid=q.tabid WHERE t.owner=" +
               s + " ORDER BY t.tabname";
    case Family::Hana:
        return "SELECT sequence_name FROM sys.sequences WHERE schema_name=" +
               s + " ORDER BY sequence_name";
    case Family::Vertica:
        return "SELECT sequence_name FROM v_catalog.sequences WHERE "
               "sequence_schema=" +
               s + " ORDER BY sequence_name";
    case Family::Xugu:
        return "SELECT q.seq_name AS sequence_name FROM sys_sequences q JOIN "
               "sys_schemas s ON s.schema_id=q.schema_id AND s.db_id=q.db_id "
               "WHERE s.schema_name=" +
               s + " AND q.is_sys=FALSE" +
               (n.database.isEmpty()
                    ? QString{}
                    : " AND q.db_id=(SELECT db_id FROM sys_databases WHERE "
                      "db_name=" +
                          literal(n.database, p.driver) + ")") +
               " ORDER BY q.seq_name";
    case Family::Phoenix:
        return "SELECT SEQUENCE_NAME FROM SYSTEM.SEQUENCE WHERE " +
               (n.schema.isEmpty()
                    ? QString("(SEQUENCE_SCHEMA IS NULL OR SEQUENCE_SCHEMA='')")
                    : "SEQUENCE_SCHEMA=" + s) +
               " ORDER BY SEQUENCE_NAME";
    case Family::Databend:
        return "SHOW SEQUENCES";
    case Family::Transwarp:
        return "SHOW SEQUENCES IN " + quote(scope(p, n), p.driver);
    case Family::TdSql:
        return "SHOW TDSQL_SEQUENCE";
    case Family::Golden:
        return "SHOW SEQUENCES";
    default:
        fail("此连接不支持独立序列对象");
    }
}
QString sequenceDetailsSql(const ConnectionProfile &p, const CatalogNode &n) {
    validateNode(p, n);
    const auto s = literal(scope(p, n), p.driver),
               name = literal(n.object, p.driver);
    if (p.driver == K::Doltgres)
        return "SELECT q.seqstart AS start_value,q.seqincrement AS "
               "increment,q.seqmin AS minimum_value,q.seqmax AS "
               "maximum_value,q.seqcache AS cache_size,q.seqcycle AS "
               "cycle_option,t.typname AS data_type FROM pg_sequence q JOIN "
               "pg_class c ON c.oid=q.seqrelid JOIN pg_namespace n ON "
               "n.oid=c.relnamespace JOIN pg_type t ON t.oid=q.seqtypid WHERE "
               "n.nspname=" +
               s + " AND c.relname=" + name;
    switch (family(p.driver)) {
    case Family::PolarEngine:
        // A normal FROM scan reads the persistent row without allocating a
        // value. Do not select NEXTVAL as an expression or call its function.
        return "SELECT * FROM " + sequenceQualifiedName(p, n);
    case Family::Derby:
        return "SELECT CAST(q.SEQUENCEDATATYPE AS VARCHAR(128)) AS data_type,"
               "q.STARTVALUE AS start_value,q.MINIMUMVALUE AS minimum_value,"
               "q.MAXIMUMVALUE AS maximum_value,q.INCREMENT AS increment,"
               "q.CYCLEOPTION AS cycle_option FROM SYS.SYSSEQUENCES q JOIN "
               "SYS.SYSSCHEMAS s ON s.SCHEMAID=q.SCHEMAID WHERE s.SCHEMANAME=" +
               s + " AND q.SEQUENCENAME=" + name;
    case Family::Great:
        return "SELECT * FROM information_schema.sequences WHERE db=" + s +
               " AND name=" + name;
    case Family::PolarX:
        return "SHOW SEQUENCES";
    case Family::Postgres:
    case Family::H2:
    case Family::Hsql:
    case Family::Standard:
    case Family::Spanner:
        return "SELECT * FROM information_schema.sequences WHERE "
               "sequence_schema=" +
               s + " AND sequence_name=" + name;
    case Family::Snowflake:
        return "SELECT * FROM " +
               (n.database.isEmpty() ? QString{}
                                     : quote(n.database, p.driver) + ".") +
               "information_schema.sequences WHERE sequence_schema=" + s +
               " AND sequence_name=" + name;
    case Family::Oracle:
        return "SELECT * FROM all_sequences WHERE sequence_owner=" + s +
               " AND sequence_name=" + name;
    case Family::OceanMySql:
        return "SELECT * FROM oceanbase.DBA_SEQUENCES WHERE sequence_owner=" +
               s + " AND sequence_name=" + name;
    case Family::SqlServer:
        return "SELECT q.*, TYPE_NAME(q.system_type_id) AS data_type FROM "
               "sys.sequences q JOIN sys.schemas s ON s.schema_id=q.schema_id "
               "WHERE s.name=" +
               s + " AND q.name=" + name;
    case Family::Maria:
        return "SELECT * FROM " + sequenceQualifiedName(p, n);
    case Family::TiDB:
        return "SELECT * FROM information_schema.sequences WHERE "
               "sequence_schema=" +
               s + " AND sequence_name=" + name;
    case Family::Db2:
        return "SELECT q.*,t.typename AS data_type FROM syscat.sequences q "
               "JOIN syscat.datatypes t ON t.typeid=q.datatypeid WHERE "
               "q.seqschema=" +
               s + " AND q.seqname=" + name + " AND q.seqtype='S'";
    case Family::Duck:
        return "SELECT * FROM duckdb_sequences() WHERE "
               "database_name=current_database() AND schema_name=" +
               s + " AND sequence_name=" + name;
    case Family::Firebird:
        return "SELECT * FROM RDB$GENERATORS WHERE TRIM(TRAILING FROM "
               "RDB$GENERATOR_NAME)=" +
               name + " AND COALESCE(RDB$SYSTEM_FLAG,0)=0";
    case Family::Informix:
        return "SELECT q.* FROM syssequences q JOIN systables t ON "
               "t.tabid=q.tabid WHERE t.owner=" +
               s + " AND t.tabname=" + name;
    case Family::Hana:
        return "SELECT * FROM sys.sequences WHERE schema_name=" + s +
               " AND sequence_name=" + name;
    case Family::Vertica:
        return "SELECT * FROM v_catalog.sequences WHERE sequence_schema=" + s +
               " AND sequence_name=" + name;
    case Family::Xugu:
        return "SELECT q.* FROM sys_sequences q JOIN sys_schemas s ON "
               "s.schema_id=q.schema_id AND s.db_id=q.db_id WHERE "
               "s.schema_name=" +
               s + " AND q.seq_name=" + name + " AND q.is_sys=FALSE" +
               (n.database.isEmpty() ? QString{}
                                     : " AND q.db_id=(SELECT db_id FROM "
                                       "sys_databases WHERE db_name=" +
                                           literal(n.database, p.driver) + ")");
    case Family::Phoenix:
        return "SELECT * FROM SYSTEM.SEQUENCE WHERE " +
               (n.schema.isEmpty()
                    ? QString("(SEQUENCE_SCHEMA IS NULL OR SEQUENCE_SCHEMA='')")
                    : "SEQUENCE_SCHEMA=" + s) +
               " AND SEQUENCE_NAME=" + name;
    case Family::Databend:
        return "DESC SEQUENCE " + sequenceQualifiedName(p, n);
    case Family::TdSql:
        return "SHOW TDSQL_SEQUENCE";
    case Family::Transwarp:
        return sequenceListSql(p, n);
    case Family::Golden:
        return command(p, "SHOW CREATE") + sequenceQualifiedName(p, n);
    default:
        fail("此连接不支持独立序列对象");
    }
}
CatalogResult loadSequenceCatalog(Database &db, const ConnectionProfile &p,
                                  const CatalogNode &n,
                                  const Cancellation &cancel) {
    CatalogResult out;
    try {
        const auto parent = resolvedSequenceNode(db, p, n, cancel);
        const auto rows = read(db, sequenceListSql(p, parent), cancel, 10000);
        QSet<QString> seen;
        for (const auto &row : rows.rows) {
            if (cancel->load()) {
                out.cancelled = true;
                out.nodes.clear();
                break;
            }
            auto name = field(rows, row,
                              {"sequence_name", "name", "seqname", "table_name",
                               "RDB$GENERATOR_NAME", "seq_name"},
                              false);
            if (name.isEmpty())
                name = row.value(0).toString();
            if (p.driver == K::Firebird)
                while (!name.isEmpty() && name.back() == QLatin1Char(' '))
                    name.chop(1);
            if (name.isEmpty() || seen.contains(name))
                continue;
            seen.insert(name);
            auto node = parent;
            node.kind = "sequence";
            node.name = node.object = name;
            node.key.clear();
            node.detail.clear();
            if (p.driver == K::PolarDbX)
                node.detail = field(rows, row, {"type"});
            node.comment.clear();
            node.tableProperties.clear();
            node.expandable = false;
            out.nodes << node;
        }
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.cancelled = cancel->load();
    }
    return out;
}
SourceDefinition readSequenceDefinition(Database &db,
                                        const ConnectionProfile &p,
                                        const CatalogNode &requested,
                                        const Cancellation &cancel) {
    const auto n = resolvedSequenceNode(db, p, requested, cancel);
    if (p.driver == K::PolarDbXStandard) {
        const auto engine = read(
            db,
            "SELECT engine FROM information_schema.tables WHERE table_schema=" +
                literal(scope(p, n), p.driver) +
                " AND table_name=" + literal(n.object, p.driver),
            cancel);
        if (engine.rows.size() != 1 ||
            engine.rows.front().value(0).toString().compare(
                "Sequence", Qt::CaseInsensitive))
            fail("此对象不是 Sequence Engine 序列，请刷新目录");
    }
    auto r = read(db, sequenceDetailsSql(p, n), cancel,
                  (p.driver == K::TdSql || p.driver == K::PolarDbX ||
                   family(p.driver) == Family::Transwarp)
                      ? 10000
                      : 2);
    if (p.driver == K::TdSql || p.driver == K::PolarDbX ||
        family(p.driver) == Family::Transwarp) {
        QVector<QVector<QVariant>> matches;
        for (const auto &row : r.rows) {
            const auto name =
                field(r, row, {"sequence_name", "seq_name", "name"}, false);
            const auto schema = field(
                r, row, {"sequence_schema", "database_name", "database", "db"});
            if ((name == n.object || name == scope(p, n) + "." + n.object) &&
                (schema.isEmpty() || schema == scope(p, n)))
                matches << row;
        }
        r.rows = matches;
    }
    if (r.rows.size() != 1)
        fail("序列不存在或无权读取，请刷新目录");
    SourceDefinition out;
    out.exists = true;
    out.node = n;
    auto params = parameters(p, r, r.rows.front());
    if (family(p.driver) == Family::Postgres && !params.contains("cache")) {
        try {
            const auto cache =
                read(db,
                     "SELECT q.seqcache AS cache_size FROM pg_sequence q JOIN "
                     "pg_class c ON c.oid=q.seqrelid JOIN pg_namespace n ON "
                     "n.oid=c.relnamespace WHERE n.nspname=" +
                         literal(n.schema, p.driver) +
                         " AND c.relname=" + literal(n.object, p.driver),
                     cancel);
            if (cache.rows.size() == 1) {
                const auto value =
                    field(cache, cache.rows.front(), {"cache_size"});
                if (!value.isEmpty())
                    params["cache"] = number(value);
            }
        } catch (const std::exception &) {
            if (cancel->load())
                throw;
        }
    }

    // ALL_SEQUENCES.LAST_NUMBER is an allocated/cache boundary, not the
    // original START value. Never use it in ALTER or conflict detection.
    QJsonArray props;
    for (int i = 0; i < r.columns.size(); ++i)
        props.append(
            QJsonObject{{"name", r.columns[i]},
                        {"value", r.rows.front().value(i).toString()}});
    QString ddl;
    for (int i = 0; i < r.columns.size(); ++i)
        if (r.columns[i].contains("create", Qt::CaseInsensitive) ||
            r.columns[i].compare("sql", Qt::CaseInsensitive) == 0) {
            const auto value = r.rows.front().value(i).toString();
            if (value.trimmed().startsWith("CREATE", Qt::CaseInsensitive)) {
                ddl = value;
                break;
            }
        }
    if (isSpanner(p.driver)) {
        const auto opt =
            read(db,
                 "SELECT option_name,option_value FROM "
                 "information_schema.sequence_options WHERE sequence_schema=" +
                     literal(n.schema, p.driver) +
                     " AND sequence_name=" + literal(n.object, p.driver),
                 cancel, 32);
        for (const auto &row : opt.rows) {
            const auto key = row.value(0).toString().toLower();
            if (QStringList{"start_with_counter", "skip_range_min",
                            "skip_range_max"}
                    .contains(key))
                params[key] = number(row.value(1).toString());
        }
        QStringList clauses;
        for (const auto &key : QStringList{"start_with_counter",
                                           "skip_range_min", "skip_range_max"})
            if (params.contains(key))
                clauses << key + " = " + params[key].toString();
        if (p.driver == K::Spanner) {
            clauses.prepend("sequence_kind = 'bit_reversed_positive'");
            ddl = "CREATE SEQUENCE " + sequenceQualifiedName(p, n) +
                  "\n  OPTIONS (" + clauses.join(", ") + ");";
        } else {
            ddl = "CREATE SEQUENCE " + sequenceQualifiedName(p, n) +
                  " BIT_REVERSED_POSITIVE";
            if (params.contains("start_with_counter"))
                ddl += "\n  START COUNTER WITH " +
                       params["start_with_counter"].toString();
            if (params.contains("skip_range_min") &&
                params.contains("skip_range_max"))
                ddl += "\n  SKIP RANGE " + params["skip_range_min"].toString() +
                       ", " + params["skip_range_max"].toString();
            ddl += ';';
        }
    }
    if (ddl.isEmpty()) {
        auto createParams = params;
        if (p.driver == K::GreatSql) {
            const auto allocated = field(r, r.rows.front(), {"start_with"});
            if (!allocated.isEmpty())
                createParams["start"] = number(allocated);
        }
        if (family(p.driver) == Family::Oracle ||
            family(p.driver) == Family::OceanMySql) {
            const auto allocated = field(r, r.rows.front(), {"last_number"});
            if (!allocated.isEmpty() && params["session"] != "true")
                createParams["start"] = number(allocated);
        }
        const auto create =
            p.driver == K::PolarDbX
                ? "CREATE " + params["sequenceType"].toString() + " SEQUENCE "
                : command(p, "CREATE");
        ddl = create + sequenceQualifiedName(p, n) +
              options(p, createParams, false) + ";";
    }
    out.sql = ddl;
    auto editParams = params;
    auto version = detectVersion(p.driver, db.serverVersion());
    if (p.driver == K::OpenGauss) {
        // JDBC may report the PostgreSQL compatibility version (9.2.4),
        // rather than the openGauss version that controls ALTER support.
        try {
            const auto actual =
                read(db, "SELECT version() AS version", cancel, 1);
            if (actual.rows.size() == 1)
                version =
                    detectVersion(p.driver, actual.rows[0].value(0).toString());
        } catch (const std::exception &) {
            if (cancel->load())
                throw;
        }
    }
    const bool maxValueOnly =
        (p.driver == K::OpenGauss || p.driver == K::GaussDb ||
         p.driver == K::GBase8c) &&
        version != DatabaseVersion::OpenGauss7;
    if (maxValueOnly) {
        editParams = {};
        if (params.contains("max"))
            editParams["max"] = params["max"];
    }
    auto edit = command(p, "ALTER") + sequenceQualifiedName(p, n) +
                options(p, editParams, true);
    if (isSpanner(p.driver))
        edit = "ALTER SEQUENCE " + sequenceQualifiedName(p, n) +
               "\n  -- 填写 SET OPTIONS (...) 或 SKIP RANGE / RESTART COUNTER "
               "WITH 参数";
    // An empty option list is intentional: the user chooses a change; do
    // not infer an increment or reset a sequence from a current value.
    if (options(p, editParams, true).isEmpty() && !isSpanner(p.driver))
        edit += "\n  -- 在此填写要修改的序列参数";
    if (p.driver == K::TdSql)
        edit = "SELECT TDSQL_SETVAL(" + sequenceQualifiedName(p,n) + ", /* 下一值 */ , 0)";
    const bool alterSupported =
        supportsSequenceAlter(p.driver) &&
        (p.driver != K::PolarDbX || params["sequenceType"] != "TIME");
    out.creationContext = {{"parameters", params},
                           {"properties", props},
                           {"editSql", alterSupported ? edit + ";" : ddl},
                           {"maxValueOnly", maxValueOnly},
                           {"alterSupported", alterSupported}};
    if (p.driver==K::Doltgres) {
        try {
            const auto schema=literal(scope(p,n),p.driver);
            const auto owner=read(db,"SELECT ns.nspname,t.relname,a.attname FROM pg_catalog.pg_class s "
                "JOIN pg_catalog.pg_namespace n ON n.oid=s.relnamespace "
                "JOIN pg_catalog.pg_depend d ON d.classid='pg_catalog.pg_class'::regclass AND d.objid=s.oid "
                "AND d.refclassid='pg_catalog.pg_class'::regclass AND d.deptype='a' "
                "JOIN pg_catalog.pg_class t ON t.oid=d.refobjid "
                "JOIN pg_catalog.pg_namespace ns ON ns.oid=t.relnamespace "
                "JOIN pg_catalog.pg_attribute a ON a.attrelid=t.oid AND a.attnum=d.refobjsubid "
                "WHERE n.nspname="+schema+" AND s.relname="+literal(n.object,p.driver)+" AND s.relkind='S'",cancel,2);
            if (owner.rows.size()>1) fail("无法唯一确认序列所属字段。");
            const auto qualifiedColumn=[&](const QVector<QVariant>& row) {
                return quote(row.at(0).toString(),p.driver)+'.'+quote(row.at(1).toString(),p.driver)+'.'+quote(row.at(2).toString(),p.driver);
            };
            const auto current=owner.rows.isEmpty() ? QString("NONE") : qualifiedColumn(owner.rows.front());
            const auto fields=read(db,"SELECT ns.nspname,t.relname,a.attname FROM pg_catalog.pg_class t "
                "JOIN pg_catalog.pg_namespace ns ON ns.oid=t.relnamespace "
                "JOIN pg_catalog.pg_attribute a ON a.attrelid=t.oid "
                "WHERE t.relkind='r' AND ns.nspname="+schema+" AND a.attnum>0 AND NOT a.attisdropped "
                "AND pg_catalog.has_table_privilege(t.oid,'SELECT') ORDER BY t.relname,a.attnum LIMIT 500",cancel,500);
            QJsonArray choices{"NONE"};
            for (const auto& row:fields.rows) choices.append(qualifiedColumn(row));
            if (current!="NONE" && !choices.contains(current)) choices.append(current);
            params["ownedBy"]=current;
            props.append(QJsonObject{{"name","所属字段"},{"value",current}});
            out.creationContext["parameters"]=params;
            out.creationContext["properties"]=props;
            out.creationContext["ownedByChoices"]=choices;
            out.creationContext["editSql"]="ALTER SEQUENCE "+sequenceQualifiedName(p,n)+" OWNED BY "+current+";";
        } catch (const std::exception&) {
            if (cancel->load()) throw;
            out.creationContext["alterSupported"]=false;
            out.creationContext["editSql"]=ddl;
        }
    }
    return out;
}
QString sequenceTemplate(const ConnectionProfile &p, const CatalogNode &n) {
    validateNode(p, n);
    if (p.driver == K::Spanner)
        return "CREATE SEQUENCE " + sequenceQualifiedName(p, n) +
               "\n  OPTIONS (sequence_kind = 'bit_reversed_positive');";
    if (p.driver == K::SpannerPostgres)
        return "CREATE SEQUENCE " + sequenceQualifiedName(p, n) +
               " BIT_REVERSED_POSITIVE;";
    return (p.driver == K::PolarDbX ? QString("CREATE SIMPLE SEQUENCE ")
                                    : command(p, "CREATE")) +
           sequenceQualifiedName(p, n) +
           options(p, {{"start", "1"}, {"increment", "1"}}, false) + ";";
}
QString sequenceEditSql(const SourceDefinition &d) {
    return d.creationContext["editSql"].toString(d.sql);
}
QString rewriteSequenceTarget(const QString &sql, const ConnectionProfile &p,
                              const CatalogNode &n) {
    const auto t = target(sql, p.driver);
    auto bytes = sql.toUtf8();
    bytes.replace(t.begin, t.end - t.begin,
                  sequenceQualifiedName(p, n).toUtf8());
    return QString::fromUtf8(bytes);
}
QString sequenceDropSql(const ConnectionProfile &p, const CatalogNode &n,
                        bool cascade) {
    writable(p, n);
    if (p.driver==K::SQLServer && cascade) return sqlServerCascadePreview(p,n);
    if (cascade && !supportsSequenceCascade(p.driver))
        fail("此连接不支持序列级联删除");
    return command(p, "DROP") + sequenceQualifiedName(p, n) +
           (cascade                                         ? " CASCADE"
            : p.driver == K::Derby || p.driver == K::HsqlDb || p.driver == K::Db2 ? " RESTRICT"
                                                            : "");
}
QString sequenceRenameSql(const ConnectionProfile &p, const CatalogNode &n,
                          const QString &newName) {
    writable(p, n);
    if (!supportsSequenceRename(p.driver))
        fail("此连接不支持序列重命名");
    quote(newName, p.driver);
    if (newName == n.object || newName.trimmed().isEmpty() ||
        newName.size() > 128)
        fail("请输入不同的有效序列名称");
    if (p.driver==K::OpenGauss && newName.toUtf8().size()>63)
        fail("openGauss 序列名称不能超过 63 字节。");
    if (p.driver == K::SQLServer)
        return "EXEC sys.sp_rename " +
               literal(sequenceQualifiedName(p, n), p.driver) + ", " +
               literal(newName, p.driver) + ", 'OBJECT'";
    if (usesOracleSql(p.driver))
        return "RENAME " + quote(n.object, p.driver) + " TO " +
               quote(newName, p.driver);
    if (p.driver==K::Oscar)
        return "ALTER TABLE "+sequenceQualifiedName(p,n)+" RENAME TO "+quote(newName,p.driver);
    if (usesInformixObjectCatalog(p.driver))
        return "RENAME SEQUENCE "+sequenceQualifiedName(p,n)+" TO "+quote(newName,p.driver);
    auto renamed = n;
    renamed.object = newName;
    if (p.driver == K::PolarDbX) {
        if (newName.size() > 64 || newName.endsWith(' ') || newName.startsWith("AUTO_SEQ_",Qt::CaseInsensitive) ||
            n.object.startsWith("AUTO_SEQ_",Qt::CaseInsensitive))
            fail("请输入用户序列的新名称，最长 64 个字符。表自增序列随所属表管理。");
        return "RENAME SEQUENCE " + sequenceQualifiedName(p,n) + " TO " + sequenceQualifiedName(p,renamed);
    }
    if (p.driver == K::TiDB || p.driver == K::PolarDbXStandard) {
        if (newName.size() > 64 || newName.endsWith(' '))
            fail("请填写不超过 64 个字符的序列名称。");
        return "RENAME TABLE " + sequenceQualifiedName(p, n) + " TO " + sequenceQualifiedName(p, renamed);
    }
    if (p.driver == K::MariaDB) {
        if (newName.size() > 64) fail("MariaDB 序列名称不能超过 64 个字符。");
        return "ALTER TABLE " + sequenceQualifiedName(p,n) + " RENAME TO " + sequenceQualifiedName(p,renamed);
    }
    return "ALTER SEQUENCE " + sequenceQualifiedName(p, n) + " RENAME TO " +
           (p.driver == K::Snowflake ? sequenceQualifiedName(p, renamed)
                                     : quote(newName, p.driver));
}
QString sequenceChangeSql(const ConnectionProfile &p,
                          const SourceDefinition &before, const CatalogNode &n,
                          const QString &sql, bool remove) {
    writable(p, n);
    if (before.exists &&
        (before.node.kind != "sequence" || before.node.object != n.object ||
         before.node.schema != n.schema || before.node.database != n.database))
        fail("已有序列的身份不能通过定义编辑器修改");
    if (remove) {
        if (!before.exists)
            fail("序列尚未创建");
        return sequenceDropSql(p, n);
    }
    if (before.exists && p.driver == K::TdSql) {
        const auto prefix = "SELECT TDSQL_SETVAL(" + sequenceQualifiedName(p,n) + ", ";
        const auto statement = sql.trimmed();
        static const QRegularExpression nextValue(R"(^([+-]?[0-9]{1,20}), 0\);$)");
        const auto match = nextValue.match(statement.mid(prefix.size()));
        bool valid = false;
        const auto value = match.captured(1).toLongLong(&valid);
        if (!statement.startsWith(prefix) || !valid || value == 0)
            fail("请用参数表单填写下一值。TDSQL 设置失败时返回 0，无法确认下一值为 0。");
        return prefix + QString::number(value) + ", 0);";
    }
    if (before.exists && p.driver==K::Doltgres) {
        const auto prefix="ALTER SEQUENCE "+sequenceQualifiedName(p,n)+" OWNED BY ";
        const auto command=sql.trimmed();
        const auto value=command.mid(prefix.size(),command.size()-prefix.size()-1);
        if (!before.creationContext.value("alterSupported").toBool() || !command.startsWith(prefix) ||
            !command.endsWith(';') || !before.creationContext["ownedByChoices"].toArray().contains(value))
            fail("DoltgreSQL 当前只支持选择同一 Schema 的所属字段，或解除所属关系。");
        return command;
    }
    if (before.exists && !supportsSequenceAlter(p.driver))
        fail("此数据库不支持 ALTER SEQUENCE；可查看属性、导出定义或删除序列");
    if (before.exists && p.driver == K::PolarDbX &&
        before.creationContext["parameters"].toObject()["sequenceType"] ==
            "TIME")
        fail("TIME 序列不支持修改参数；可查看定义或删除序列");
    if (sql.contains(QChar(0)) || sql.toUtf8().size() > 1024 * 1024)
        fail("序列定义包含空字符或超过 1 MB");
    const auto t = target(sql, p.driver);
    if (t.verb != (before.exists ? "ALTER" : "CREATE"))
        fail(before.exists ? "修改已有序列请使用 ALTER SEQUENCE，禁止删除重建"
                           : "新建序列请使用 CREATE SEQUENCE");
    QStringList expected;
    if (p.driver == K::Snowflake && !n.database.isEmpty())
        expected << n.database;
    if (!globalScope(p.driver) && !scope(p, n).isEmpty())
        expected << scope(p, n);
    expected << n.object;
    if (t.names != expected &&
        !(t.names.size() == 1 && t.names.back() == n.object))
        fail("SQL 中的序列名称与当前编辑对象不一致");
    // Always qualify even an unqualified input to avoid search_path drift.
    const auto rewritten = rewriteSequenceTarget(sql, p, n);
    if (p.driver == K::Derby) {
        // JDBC expects server SQL without the client script terminator.
        const auto bytes = rewritten.toUtf8();
        const auto source = std::string_view(bytes.constData(), bytes.size());
        const auto spans = sql::splitStatements(source, dialect(p.driver));
        if (spans.size() != 1)
            fail("序列编辑器一次只能保存一条语句");
        const auto statement =
            sql::statementSource(source, spans.front(), dialect(p.driver));
        return QString::fromUtf8(statement.data(), int(statement.size()));
    }
    return rewritten;
}
SourceDesignResult applySequenceChanges(Database &db,
                                        const ConnectionProfile &p,
                                        const SourceDefinition &before,
                                        const CatalogNode &n,
                                        const QString &sql, bool remove,
                                        const Cancellation &cancel) {
    SourceDesignResult out;
    out.definition = before;
    bool attempted = false;
    try {
        const auto statement = sequenceChangeSql(p, before, n, sql, remove);
        if (p.driver==K::Doltgres) prepareDoltgresWrite(db,n.database.isEmpty() ? p.database : n.database,cancel);
        if (p.driver == K::XuguDb || p.driver == K::PolarDbX)
            resolvedSequenceNode(db, p, n, cancel);
        if (cancel->load())
            fail("操作已停止");
        if (before.exists) {
            const auto fresh =
                readSequenceDefinition(db, p, before.node, cancel);
            if (fresh.creationContext["parameters"] !=
                before.creationContext["parameters"])
                fail("序列参数已被其他会话修改，请重新读取后核对");
            if (p.driver==K::Doltgres && !remove)
                sequenceChangeSql(p,fresh,n,statement,false);
        }
        attempted = true;
        const auto result = read(db, statement, cancel, 1);
        if (p.driver == K::TdSql && before.exists && !remove) {
            bool valid = false;
            const auto value = result.rows.value(0).value(0).toLongLong(&valid);
            const auto requested = statement.section(',',-2,-2).trimmed().toLongLong();
            if (result.rows.size() != 1 || !valid || !value || value != requested)
                fail("TDSQL 未推进序列。下一值需要大于当前值。");
        }
        out.applied = true;
        out.deleted = remove;
        out.definition.node = n;
        out.definition.exists = !remove;
        if (!remove) {
            try {
                out.definition = readSequenceDefinition(db, p, n, cancel);
            } catch (const std::exception &e) {
                out.refreshError = QString::fromUtf8(e.what());
            }
        }
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.cancelled = cancel->load();
        out.partial = attempted && (out.cancelled || !db.healthy());
    }
    return out;
}
SourceDesignResult applySequenceChanges(const ConnectionProfile &p,
                                        const SourceDefinition &before,
                                        const CatalogNode &n,
                                        const QString &sql, bool remove,
                                        const Cancellation &cancel) {
    try {
        sequenceChangeSql(p, before, n, sql, remove);
        if (cancel->load())
            fail("操作已停止");
        auto target=p.driver==K::Doltgres ? scopeDatabase(p,n) : p;
        if (target.driver==K::Doltgres) target.advanced.initialSql.clear();
        auto db = connectDatabase(target);
        return applySequenceChanges(*db, target, before, n, sql, remove, cancel);
    } catch (const std::exception &e) {
        SourceDesignResult out;
        out.definition = before;
        out.error = QString::fromUtf8(e.what());
        out.cancelled = cancel->load();
        return out;
    }
}

QJsonObject sequenceParameterDefaults(const ConnectionProfile &p,
                                      const SourceDefinition &before) {
    auto raw = before.exists ? before.creationContext["parameters"].toObject()
                             : QJsonObject{};
    if (!before.exists && !isSpanner(p.driver)) {
        raw["start"] = "1";
        raw["increment"] = "1";
        if (p.driver == K::PolarDbX)
            raw["sequenceType"] = "SIMPLE";
        if (p.driver == K::PolarDbXStandard)
            raw["sequenceType"] = "NUMBER";
    }
    QJsonObject out;
    for (const auto &field : sequenceParameterFields(p, before, raw))
        if (raw.contains(field.key))
            out[field.key] = raw[field.key];
    return out;
}
QVector<SequenceParameterField>
sequenceParameterFields(const ConnectionProfile &p,
                        const SourceDefinition &before,
                        const QJsonObject &values) {
    QVector<SequenceParameterField> fields;
    if (!supportsSequences(p))
        return fields;
    const auto f = family(p.driver);
    const auto baseline = before.creationContext["parameters"].toObject();
    const auto type = before.exists
                          ? baseline["sequenceType"].toString()
                          : values["sequenceType"].toString(
                                p.driver == K::PolarDbX ? "SIMPLE" : "NUMBER");
    const auto add = [&](const char *key, const char *label,
                         QStringList choices = {}, QString hint = {}) {
        fields << SequenceParameterField{key, label, std::move(choices),
                                         std::move(hint)};
    };
    if (p.driver==K::Doltgres && before.exists) {
        QStringList choices;
        for (const auto& value:before.creationContext["ownedByChoices"].toArray())
            choices<<value.toString();
        if (!choices.isEmpty())
            add("ownedBy","所属字段",choices,"选择同一 Schema 下的字段，或选择 NONE 解除所属关系");
        return fields;
    }
    if (p.driver == K::TdSql && before.exists) {
        add("nextValue","下一值",{},"仅接受大于当前值的非零整数");
        return fields;
    }
    if (isSpanner(p.driver)) {
        if (!before.exists)
            add("start_with_counter", "计数器起点", {},
                "仅新建时设置；已有序列不重置计数器");
        add("skip_range_min", "跳过范围下界");
        add("skip_range_max", "跳过范围上界");
        return fields;
    }
    if (before.exists && before.creationContext["maxValueOnly"].toBool()) {
        add("max", "最大值");
        return fields;
    }
    if (f == Family::PolarX || f == Family::PolarEngine) {
        if (!before.exists)
            add("sequenceType", "序列类型",
                f == Family::PolarX
                    ? QStringList{"SIMPLE", "NEW", "GROUP", "TIME"}
                    : QStringList{"NUMBER", "TIMESTAMP"},
                f == Family::PolarX
                    ? "NEW 需要 AUTO 模式数据库；已有序列不切换类型"
                    : "NUMBER 为数值序列，TIMESTAMP 为时间戳序列");
        if (type == "TIME")
            return fields;
        if (type == "TIMESTAMP") {
            add("cache", "缓存秒数", {}, "1 至 300 秒");
            return fields;
        }
        if (type == "GROUP") {
            if (!before.exists) {
                add("start", "参考起点", {}, "可留空；实际起点由服务端分配");
                add("unit_count", "节点数量");
                add("unit_index", "节点索引", {}, "从 0 开始，小于节点数量");
            }
            return fields;
        }
    }
    if (!before.exists && supportsSequenceTypeClause(p))
        add("type", "数据类型", {"SMALLINT", "INTEGER", "BIGINT"});
    if (!before.exists)
        add("start", f == Family::Firebird ? "起始参数" : "起始值", {},
            f == Family::Firebird
                ? "Firebird 3 首次取值为起点加步长；4 及以上版本从起点开始"
                : QString{});
    add("increment", "步长");
    if (f != Family::Firebird && f != Family::Databend &&
        f != Family::Snowflake) {
        if (f != Family::PolarX)
            add("min", "最小值");
        add("max", "最大值");
    }
    const bool session = p.driver == K::Oracle && baseline["session"] == "true";
    if (f != Family::Firebird && f != Family::Duck && f != Family::Databend &&
        f != Family::Snowflake && f != Family::Hsql && f != Family::Derby &&
        f != Family::PolarX && !session)
        add("cache", "缓存数量", {},
            p.driver == K::Doltgres ? "此版本仅支持 1"
                                    : "留空使用默认值或保留当前设置");
    if (f != Family::Firebird && f != Family::Databend &&
        f != Family::Snowflake)
        add("cycle", "循环", {"false", "true"});
    if ((f == Family::Oracle || f == Family::Snowflake || f == Family::Db2 ||
         f == Family::Informix || f == Family::Great) &&
        !session)
        add("order", "保证顺序", {"false", "true"});
    return fields;
}
namespace {
QString canonicalSequenceInteger(QString value) {
    value = number(value.trimmed());
    const bool negative = value.startsWith('-');
    if (value.startsWith('+') || negative)
        value.remove(0, 1);
    while (value.size() > 1 && value.startsWith('0'))
        value.remove(0, 1);
    return negative && value != "0" ? '-' + value : value;
}
int compareSequenceIntegers(QString a, QString b) {
    a = canonicalSequenceInteger(a);
    b = canonicalSequenceInteger(b);
    const bool an = a.startsWith('-'), bn = b.startsWith('-');
    if (an != bn)
        return an ? -1 : 1;
    if (an) {
        a.remove(0, 1);
        b.remove(0, 1);
    }
    const int magnitude = a.size() == b.size()  ? QString::compare(a, b)
                          : a.size() < b.size() ? -1
                                                : 1;
    return an ? -magnitude : magnitude;
}
} // namespace
QString sequenceParameterSql(const ConnectionProfile &p,
                             const SourceDefinition &before,
                             const CatalogNode &n, const QJsonObject &values) {
    writable(p, n);
    const auto f = family(p.driver);
    const auto original = before.creationContext["parameters"].toObject();
    if (before.exists &&
        (!supportsSequenceAlter(p.driver) ||
         !before.creationContext.value("alterSupported").toBool(true)))
        fail("此序列不支持参数修改；可以查看定义或新建序列");
    if (before.exists && p.driver == K::PolarDbX &&
        (original["sequenceType"] == "TIME" ||
         original["sequenceType"] == "GROUP"))
        fail("此类型没有不重置起点的可视化修改参数；可使用编辑定义");
    const auto fields = sequenceParameterFields(p, before, values);
    QJsonObject selected;
    QSet<QString> known;
    for (const auto &field : fields) {
        known.insert(field.key);
        const auto input = values[field.key];
        if (!input.isUndefined() && !input.isString())
            fail("序列参数必须是文本值");
        auto value = input.toString().trimmed();
        if (value.isEmpty())
            continue;
        if (!field.choices.isEmpty()) {
            if (!field.choices.contains(value))
                fail("无效的" + field.label);
        } else
            value = canonicalSequenceInteger(value);
        auto previous = original[field.key].toString();
        if (field.choices.isEmpty() && !previous.isEmpty())
            previous = canonicalSequenceInteger(previous);
        if (!before.exists || value != previous)
            selected[field.key] = value;
    }
    for (auto it = values.begin(); it != values.end(); ++it)
        if (!known.contains(it.key()) && !it.value().toString().isEmpty())
            fail("此数据库不支持参数：" + it.key());
    if (before.exists && selected.isEmpty())
        fail("尚未修改序列参数");
    if (before.exists && p.driver==K::Doltgres)
        return sequenceChangeSql(p,before,n,"ALTER SEQUENCE "+sequenceQualifiedName(p,n)+
            " OWNED BY "+selected["ownedBy"].toString()+";",false);
    auto effective = original;
    for (auto it = selected.begin(); it != selected.end(); ++it)
        effective[it.key()] = it.value();
    if (selected.contains("increment") && selected["increment"] == "0")
        fail("步长不能为 0");
    if (selected.contains("cache")) {
        const auto cache = selected["cache"].toString();
        if (compareSequenceIntegers(cache, "0") < 0)
            fail("缓存不能小于 0");
        if ((f == Family::Postgres || f == Family::Standard ||
             f == Family::Hana || f == Family::Vertica ||
             f == Family::Phoenix || f == Family::Xugu ||
             f == Family::Golden) &&
            cache == "0")
            fail("此数据库的缓存数量必须为正整数");
        if (p.driver == K::Doltgres && cache != "1")
            fail("DoltgreSQL 此版本仅支持 CACHE 1");
    }
    const auto min = effective["min"].toString(),
               max = effective["max"].toString();
    if (!min.isEmpty() && !max.isEmpty() &&
        compareSequenceIntegers(min, max) >= 0)
        fail("最大值必须大于最小值");
    if (!before.exists && selected.contains("start")) {
        const auto start = selected["start"].toString();
        if ((!min.isEmpty() && compareSequenceIntegers(start, min) < 0) ||
            (!max.isEmpty() && compareSequenceIntegers(start, max) > 0))
            fail("起始值必须位于最小值和最大值之间");
    }
    if (p.driver == K::TdSql && before.exists) {
        const auto value = selected["nextValue"].toString();
        if ((!min.isEmpty() && compareSequenceIntegers(value,min) < 0) ||
            (!max.isEmpty() && compareSequenceIntegers(value,max) > 0))
            fail("下一值必须位于序列的最小值和最大值之间。");
        return sequenceChangeSql(p,before,n,
            "SELECT TDSQL_SETVAL(" + sequenceQualifiedName(p,n) + ", " + value + ", 0);",false);
    }
    QString sql;
    if (isSpanner(p.driver)) {
        const auto lo = effective["skip_range_min"].toString(),
                   hi = effective["skip_range_max"].toString();
        if (lo.isEmpty() != hi.isEmpty())
            fail("请同时填写跳过范围的上下界");
        if (!lo.isEmpty() && compareSequenceIntegers(lo, hi) > 0)
            fail("跳过范围的下界不能大于上界");
        const auto start = selected["start_with_counter"].toString();
        if (!start.isEmpty() && compareSequenceIntegers(start, "0") < 0)
            fail("计数器起点不能小于 0");
        sql = command(p, before.exists ? "ALTER" : "CREATE") +
              sequenceQualifiedName(p, n);
        if (p.driver == K::Spanner) {
            QStringList options;
            if (!before.exists)
                options << "sequence_kind = 'bit_reversed_positive'";
            if (!start.isEmpty())
                options << "start_with_counter = " + start;
            if (!lo.isEmpty())
                options << "skip_range_min = " + lo << "skip_range_max = " + hi;
            sql += before.exists ? " SET OPTIONS (" : " OPTIONS (";
            sql += options.join(", ") + ")";
        } else {
            if (!before.exists)
                sql += " BIT_REVERSED_POSITIVE";
            if (!start.isEmpty())
                sql += " START COUNTER WITH " + start;
            if (!lo.isEmpty())
                sql += " SKIP RANGE " + lo + ", " + hi;
        }
    } else {
        if (f == Family::PolarX || f == Family::PolarEngine) {
            const auto type =
                before.exists ? original["sequenceType"].toString()
                              : values["sequenceType"].toString(
                                    f == Family::PolarX ? "SIMPLE" : "NUMBER");
            selected["sequenceType"] = type;
            if (type == "GROUP") {
                const auto count = selected["unit_count"].toString(),
                           index = selected["unit_index"].toString();
                if (count.isEmpty() != index.isEmpty())
                    fail("请同时填写节点数量与索引");
                if (!count.isEmpty() &&
                    (compareSequenceIntegers(count, "1") < 0 ||
                     compareSequenceIntegers(index, "0") < 0 ||
                     compareSequenceIntegers(index, count) >= 0))
                    fail("节点索引必须从 0 开始且小于节点数量");
            }
            if (f == Family::PolarEngine && type == "TIMESTAMP" &&
                selected.contains("cache") &&
                (compareSequenceIntegers(selected["cache"].toString(), "1") <
                     0 ||
                 compareSequenceIntegers(selected["cache"].toString(), "300") >
                     0))
                fail("时间戳序列缓存应为 1 至 300 秒");
        }
        sql =
            f == Family::PolarX && !before.exists
                ? "CREATE " + selected["sequenceType"].toString() + " SEQUENCE "
                : command(p, before.exists ? "ALTER" : "CREATE");
        sql += sequenceQualifiedName(p, n) +
               options(p, selected, before.exists, true);
    }
    return sequenceChangeSql(p, before, n, sql + ";");
}
} // namespace quesail
