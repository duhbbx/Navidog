#include "quesail/informix.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/package_design.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QRegularExpression>
#include <QVersionNumber>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
bool transwarp(K k) { return usesTranswarpWarehouse(k); }
[[noreturn]] void fail(const QString &s) {
    throw std::runtime_error(s.toStdString());
}
bool oracle(K k) {
    return usesOracleSql(k) || k == K::Dameng || k == K::YashanDb ||
           k == K::HighGo || k == K::SunDb || k == K::Oscar || k == K::Db2 ||
           k == K::PolarDbPostgres || k == K::GoldenDb;
}
QString oracleObjects(K k) {
    return k == K::Db2     ? "SYSIBMADM.ALL_OBJECTS"
           : k == K::SunDb ? "DICTIONARY_SCHEMA.ALL_OBJECTS"
                           : "all_objects";
}
QString oracleSources(K k) {
    return k == K::Db2     ? "SYSIBMADM.ALL_SOURCE"
           : k == K::SunDb ? "DICTIONARY_SCHEMA.ALL_SOURCE"
                           : "all_source";
}
QString oracleScope(K k) {
    return k == K::Db2     ? "object_schema"
           : k == K::SunDb ? "schema_name"
                           : "owner";
}
bool gauss(K k) {
    return k == K::OpenGauss || k == K::GaussDb || k == K::Vastbase ||
           k == K::GBase8c || k == K::MogDb;
}
bool postgresPackages(K k) {
    return gauss(k) || k == K::Kingbase || k == K::UxDb || k == K::OpenTenBase;
}
QString postgresPackageTable(K k) {
    return k == K::Kingbase      ? "sys_catalog.sys_package"
           : k == K::UxDb        ? "ux_catalog.ux_pkg"
           : k == K::OpenTenBase ? "pg_catalog.pg_package"
                                 : "pg_catalog.gs_package";
}
QString postgresNamespaceTable(K k) {
    return k == K::Kingbase ? "sys_catalog.sys_namespace"
           : k == K::UxDb   ? "ux_catalog.ux_namespace"
                            : "pg_catalog.pg_namespace";
}
bool postgres(K k) {
    return usesPostgresCompatibleSql(k) || gauss(k) || k == K::IvorySql;
}
QString ivoryIdentifierCase(QString name, bool quoted) {
    bool upper = false, lower = false;
    for (const auto c : name) {
        upper |= c >= 'A' && c <= 'Z';
        lower |= c >= 'a' && c <= 'z';
    }
    if (quoted && upper && lower)
        return name;
    const bool toUpper = quoted && !upper;
    for (int i = 0; i < name.size(); ++i) {
        const auto c = name.at(i).unicode();
        if (toUpper && c >= 'a' && c <= 'z')
            name[i] = QChar(ushort(c - ('a' - 'A')));
        else if (!toUpper && c >= 'A' && c <= 'Z')
            name[i] = QChar(ushort(c + ('a' - 'A')));
    }
    return name;
}
QString packageIdentifier(const QString &name, K kind) {
    // IvorySQL's default Oracle parser swaps uniformly cased quoted names.
    // The conversion is its own inverse, so encode stable catalog names here.
    if (kind == K::IvorySql) return quoteIdentifier(ivoryIdentifierCase(name, true), K::PostgreSQL);
    return quoteIdentifier(name,
                           transwarp(kind) ? K::MariaDB : kind == K::GoldenDb ? K::Oracle : kind);
}
QString lit(QString s, K k) {
    if (transwarp(k)) {
        s.replace("\\", "\\\\");
        s.replace("'", "\\'");
        return "'" + s + "'";
    }
    if (k == K::MariaDB)
        return s.isEmpty()
                   ? QString("''")
                   : "CONVERT(X'" + QString::fromLatin1(s.toUtf8().toHex()) +
                         "' USING utf8mb4)";
    if (postgres(k))
        s.replace("\\", "\\\\");
    s.replace("'", "''");
    return (postgres(k) ? "E'" : "'") + s + "'";
}
QString scope(const ConnectionProfile &p, const CatalogNode &n) {
    if (p.driver == K::GoldenDb || transwarp(p.driver))
        return n.schema.isEmpty()
                   ? (n.database.isEmpty() ? p.database : n.database)
                   : n.schema;
    return p.driver == K::MariaDB
               ? (n.database.isEmpty() ? p.database : n.database)
               : n.schema;
}
QString packageCatalogIdentifier(const QString &name, K driver, const QVariant &quotedName) {
    if (driver == K::HighGo && quotedName.toString() == name) {
        static const QRegularExpression ordinary(R"(\A[a-z_][a-z0-9_]*\z)");
        if (ordinary.match(name).hasMatch()) return name;
    }
    return packageIdentifier(name,driver);
}
QString qualified(const ConnectionProfile &p, const CatalogNode &n) {
    if (p.driver == K::Firebird || p.driver == K::GBase8s)
        return quoteIdentifier(n.object, p.driver);
    const auto schema = scope(p, n);
    return (schema.isEmpty() ? QString{} :
        packageCatalogIdentifier(schema,p.driver,n.tableProperties.value("highGoBarePackageSchema")) + ".") +
        packageCatalogIdentifier(n.object,p.driver,n.tableProperties.value("highGoBarePackageName"));
}
void identity(const ConnectionProfile &p, const CatalogNode &n) {
    if (!supportsPackages(p.driver) || !isPackageObject(n.kind))
        fail("此数据库不支持程序包");
    // Wire sessions can use different identifier escaping modes. Reject
    // ambiguous backslashes until the corresponding mode can be verified.
    if ((p.driver == K::GoldenDb || transwarp(p.driver)) &&
        (n.object.contains('\\') || scope(p, n).contains('\\')))
        fail("此数据库的包名和命名空间暂不接受反斜杠，请使用原始 SQL "
             "管理此名称");
    if (n.object.trimmed().isEmpty() || n.object.contains(QChar(0)) ||
        scope(p, n).contains(QChar(0)) ||
        (p.driver != K::Firebird && scope(p, n).isEmpty()))
        fail("请重新选择带有数据库 / Schema 的程序包");
    if (p.driver == K::IvorySql && (n.object.toUtf8().size() > 63 ||
                                    n.schema.toUtf8().size() > 63))
        fail("IvorySQL 包名与 Schema 不能超过 63 UTF8 字节");
}
QueryResult read(Database &db, const QString &sql, const Cancellation &cancel,
                 QueryLimits limits = {50000, 8 * 1024 * 1024, 1024 * 1024},
                 bool allowCatalogPrefix = false) {
    if (cancel->load())
        fail("操作已停止");
    limits.rejectInvalidTextEncoding = true;
    auto r = db.execute(sql, limits, cancel);
    if (r.cancelled || cancel->load())
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
    if ((!allowCatalogPrefix && r.truncated) || r.cellTruncated)
        fail("包定义或目录超过完整读取上限，请缩小范围");
    return r;
}
void transactionAction(Database &db, TransactionAction action,
                       const Cancellation &cancel) {
    const auto r = db.transaction(action, cancel);
    if (r.cancelled || cancel->load())
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
}
void execute(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel->load())
        fail("操作已停止");
    const auto r = db.executeDefinition(sql, {}, cancel);
    if (r.cancelled || cancel->load())
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
}
int column(const QueryResult &r, const QString &key) {
    for (int i = 0; i < r.columns.size(); ++i)
        if (r.columns[i].compare(key, Qt::CaseInsensitive) == 0)
            return i;
    return -1;
}
QString value(const QueryResult &r, const QVector<QVariant> &row,
              const QString &key) {
    return row.value(column(r, key)).toString();
}
sql::Dialect dialect(K k) {
    return k == K::MariaDB || transwarp(k) ? sql::Dialect::MySQL
           : k == K::Firebird              ? sql::Dialect::Firebird
           : k == K::OpenTenBase || k == K::IvorySql || k == K::HighGo
                                           ? sql::Dialect::PostgreSQL
                                           : sql::Dialect::Oracle;
}
struct Header {
    QByteArray bytes;
    QVector<sql::Token> tokens;
    int begin = 0, verbEnd = 0, nameBegin = 0, nameEnd = 0, afterName = 0;
    QString name, schema;
    bool body = false, wrapped = false;
};
QString tokenText(const Header &h, int i) {
    if (i < 0 || i >= h.tokens.size())
        return {};
    return QString::fromUtf8(
        h.bytes.mid(h.tokens[i].begin, h.tokens[i].end - h.tokens[i].begin));
}
QString identifierAt(const Header &h, int i, K kind) {
    if (i < 0 || i >= h.tokens.size())
        fail("包名不完整");
    auto s = tokenText(h, i);
    const auto t = h.tokens[i];
    if (kind == K::HighGo && t.kind == sql::TokenKind::Identifier &&
        s.startsWith("U&\"", Qt::CaseInsensitive))
        return decodeIvorySqlIdentifier(s);
    if (t.kind == sql::TokenKind::Identifier ||
        ((kind == K::MariaDB || transwarp(kind)) &&
         t.kind == sql::TokenKind::String && s.startsWith('"'))) {
        const auto q = s.left(1);
        s = s.mid(1, s.size() - 2);
        s.replace(q + q, q);
        return kind == K::IvorySql ? ivoryIdentifierCase(s, true) : s;
    }
    if (t.kind != sql::TokenKind::Word)
        fail("包名无效");
    if (kind == K::IvorySql)
        return ivoryIdentifierCase(s, false);
    return kind == K::MariaDB ? s
           : postgres(kind) || kind == K::GBase8s || transwarp(kind)
               ? s.toLower()
               : s.toUpper();
}
QString xuguCatalog(const CatalogNode &n) {
    return " FROM ALL_PACKAGES p JOIN ALL_SCHEMAS s ON s.DB_ID=p.DB_ID AND "
           "s.SCHEMA_ID=p.SCHEMA_ID WHERE p.DB_ID=CURRENT_DB_ID AND "
           "s.SCHEMA_NAME=" +
           lit(n.schema, K::XuguDb);
}
bool truth(const QString &v) {
    return v.compare("t", Qt::CaseInsensitive) == 0 ||
           v.compare("true", Qt::CaseInsensitive) == 0 || v == "1";
}
void verifyOpenTenBaseMode(Database &db, const ConnectionProfile &p,
                           const Cancellation &cancel) {
    if (p.driver != K::OpenTenBase)
        return;
    const auto mode = read(db, "SHOW sql_mode", cancel, {1, 8192, 4096});
    if (mode.rows.size() != 1 ||
        mode.rows[0].value(0).toString().compare("opentenbase_ora",
                                                 Qt::CaseInsensitive) != 0)
        fail("OpenTenBase 包管理需要 Oracle 模式数据库，请选择使用 "
             "template0_ora / template1_ora 创建的数据库");
}
void verifyPackageDatabase(Database &db, K kind, const CatalogNode &n,
                           const Cancellation &cancel) {
    if (cancel->load())
        fail("操作已停止");
    const auto r =
        kind == K::GBase8s
            ? read(db, "SELECT DBINFO('dbname') FROM systables WHERE tabid=1",
                   cancel, {1, 8192, 1024})
            : db.jdbcMetadata(JdbcMetadata::CurrentCatalog, {}, {},
                              {1, 8192, 1024}, cancel);
    if (r.cancelled || cancel->load())
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
    if (r.truncated || r.cellTruncated || r.rows.size() != 1 ||
        r.rows[0].value(0).toString().isEmpty() ||
        (!n.database.isEmpty() &&
         (kind == K::GBase8s ? r.rows[0].value(0).toString().trimmed()
                             : r.rows[0].value(0).toString()) != n.database))
        fail("无法确认程序包所属数据库，请重新打开当前连接的 Schema");
}
Header header(const QString &source, K kind) {
    Header h;
    h.bytes = source.toUtf8();
    if (h.bytes.size() > 4 * 1024 * 1024 || source.contains(QChar(0)))
        fail("包定义超过 4 MB 或包含空字符");
    if (kind == K::MariaDB || kind == K::Firebird) {
        const auto trimmed = source.trimmed();
        if (trimmed.startsWith("DELIMITER", Qt::CaseInsensitive) ||
            trimmed.startsWith("SET TERM", Qt::CaseInsensitive)) {
            const auto spans = sql::splitStatements(
                std::string_view(h.bytes.constData(), h.bytes.size()),
                dialect(kind));
            if (spans.size() != 1)
                fail("包编辑器一次只能保存一个包定义");
            h.bytes =
                h.bytes.mid(spans[0].begin, spans[0].end - spans[0].begin);
        }
    }
    const auto parsed = sql::lex(
        std::string_view(h.bytes.constData(), h.bytes.size()), dialect(kind));
    for (const auto &t : parsed.tokens)
        if (t.kind != sql::TokenKind::Comment)
            h.tokens << t;
    auto raw = [&](int i) {
        return i < h.tokens.size() ? QString::fromUtf8(h.bytes.mid(
                                         h.tokens[i].begin,
                                         h.tokens[i].end - h.tokens[i].begin))
                                   : QString{};
    };
    auto word = [&](int i) {
        return i < h.tokens.size() && h.tokens[i].kind == sql::TokenKind::Word
                   ? raw(i).toUpper()
                   : QString{};
    };
    if (word(0) != "CREATE" &&
        !(kind == K::Firebird && (word(0) == "ALTER" || word(0) == "RECREATE")))
        fail("请输入完整的 CREATE PACKAGE / CREATE PACKAGE BODY 定义");
    int i = 1;
    h.begin = h.tokens[0].begin;
    h.verbEnd = h.tokens[0].end;
    if (word(i) == "OR") {
        if (word(i + 1) != "REPLACE" &&
            !(kind == K::Firebird && word(i + 1) == "ALTER"))
            fail("无效的包定义");
        h.verbEnd = h.tokens[i + 1].end;
        i += 2;
    }
    if (word(i) == "EDITIONABLE" || word(i) == "NONEDITIONABLE")
        ++i;
    if (kind == K::XuguDb && word(i) == "FORCE")
        ++i;
    // MariaDB SHOW CREATE may include a DEFINER before PACKAGE.
    if (kind == K::MariaDB && word(i) == "DEFINER") {
        while (i < h.tokens.size() && word(i) != "PACKAGE")
            ++i;
    }
    if (word(i++) != "PACKAGE")
        fail("当前对象需要 PACKAGE 定义");
    if (word(i) == "BODY") {
        h.body = true;
        ++i;
    }
    if (word(i) == "IF" && word(i + 1) == "NOT" && word(i + 2) == "EXISTS")
        fail("对象设计器不接受 IF NOT EXISTS，请移除此选项");
    h.nameBegin = h.tokens.value(i).begin;
    h.name = identifierAt(h, i, kind);
    h.nameEnd = h.tokens[i++].end;
    if (raw(i) == ".") {
        ++i;
        h.schema = h.name;
        h.name = identifierAt(h, i, kind);
        h.nameEnd = h.tokens[i++].end;
    }
    if (raw(i) == ".")
        fail("包名只能使用 Schema / 数据库和对象两部分");
    h.afterName = i;
    h.wrapped = usesOracleSql(kind) && word(i) == "WRAPPED";
    if (!parsed.diagnostics.empty()) {
        // The encoded region is opaque, so only tokenize the SQL header for
        // diagnostics. Its content is validated separately before submission.
        const auto prefix = h.wrapped
                                ? sql::lex(std::string_view(h.bytes.constData(),
                                                            h.tokens[i].end),
                                           dialect(kind))
                                : parsed;
        if (!prefix.diagnostics.empty())
            fail(QString::fromStdString(prefix.diagnostics.front().message));
    }
    return h;
}
bool mariaPackageUsesOracleSyntax(const Header &h) {
    auto i = h.afterName;
    while (i < h.tokens.size()) {
        if (h.tokens[i].kind != sql::TokenKind::Word)
            return false;
        const auto word = tokenText(h, i).toUpper();
        if (word == "COMMENT")
            i += 2;
        else if (word == "SQL" && tokenText(h, i + 1).compare("SECURITY", Qt::CaseInsensitive) == 0)
            i += 3;
        else
            return word == "AS" || word == "IS";
    }
    return false;
}
bool mariaOracleSqlMode(const QString &mode) {
    return mode.split(',').contains("ORACLE", Qt::CaseInsensitive);
}
QString wrappedSource(Header h, const ConnectionProfile &p,
                      const CatalogNode &n) {
    const auto payloadBegin = h.tokens[h.afterName].end;
    auto payload = QString::fromUtf8(h.bytes.mid(payloadBegin)).trimmed();
    if (payload.endsWith("\n/")) {
        const auto slash = h.bytes.lastIndexOf('/');
        h.bytes.truncate(slash);
        payload = QString::fromUtf8(h.bytes.mid(payloadBegin)).trimmed();
    }
    const auto lines = payload.split('\n');
    if (lines.size() < 4 ||
        lines[0].trimmed().compare("a000000", Qt::CaseInsensitive) != 0)
        fail("无法识别此 WRAPPED 包格式，请使用原始未包装源码修改定义");
    static const QRegularExpression hex("^[0-9A-Fa-f]+$"),
        sizes("^[0-9A-Fa-f]+[ \\t]+[0-9A-Fa-f]+$"),
        base64("^[A-Za-z0-9+/]+={0,2}$");
    int i = 1;
    while (i < lines.size() && hex.match(lines[i].trimmed()).hasMatch())
        ++i;
    if (i < 2 || i >= lines.size() ||
        !sizes.match(lines[i++].trimmed()).hasMatch() || i >= lines.size())
        fail("WRAPPED 包编码头不完整，请使用完整的包装定义");
    QByteArray encoded;
    for (; i < lines.size(); ++i) {
        const auto line = lines[i].trimmed();
        if (!base64.match(line).hasMatch())
            fail("WRAPPED 包定义包含无效编码或额外 SQL，请使用完整的包装定义");
        encoded += line.toLatin1();
    }
    if (!QByteArray::fromBase64Encoding(
            encoded, QByteArray::AbortOnBase64DecodingErrors))
        fail("WRAPPED 包编码不完整，请使用完整的包装定义");
    h.bytes.replace(h.nameBegin, h.nameEnd - h.nameBegin,
                    qualified(p, n).toUtf8());
    return QString::fromUtf8(h.bytes).trimmed();
}
QString normalized(const QString &source, const ConnectionProfile &p,
                   const CatalogNode &n) {
    auto h = header(source, p.driver);
    const auto equal = [&](const QString &a, const QString &b) {
        return transwarp(p.driver) ? a.compare(b, Qt::CaseInsensitive) == 0
                                   : a == b;
    };
    if (h.body != (n.kind == "packageBody") || !equal(h.name, n.object) ||
        (!h.schema.isEmpty() && !equal(h.schema, scope(p, n))))
        fail("定义中的包名、Schema 或包头 / 包体类型与当前对象不一致");
    if (h.wrapped)
        return wrappedSource(h, p, n);
    const auto raw = [&](int i) { return tokenText(h, i); };
    const auto word = [&](int i) {
        return i >= 0 && i < h.tokens.size() && h.tokens[i].kind == sql::TokenKind::Word
                   ? raw(i).toUpper()
                   : QString{};
    };
    if (p.driver == K::OpenTenBase || p.driver == K::IvorySql) {
        for (int i = h.afterName; i + 1 < h.tokens.size(); ++i) {
            if (word(i) != "AS" && word(i) != "IS")
                continue;
            if (h.tokens[i + 1].kind != sql::TokenKind::String ||
                !raw(i + 1).startsWith('$'))
                break;
            int tail = i + 2, end = h.bytes.size();
            if (tail < h.tokens.size() && raw(tail) == ";")
                ++tail;
            if (tail < h.tokens.size() && raw(tail) == "/") {
                end = h.tokens[tail].begin;
                ++tail;
            }
            if (tail != h.tokens.size())
                fail("包定义结束后包含其他 SQL，请移除后保存");
            h.bytes.truncate(end);
            h.bytes.replace(h.nameBegin, h.nameEnd - h.nameBegin,
                            qualified(p, n).toUtf8());
            return QString::fromUtf8(h.bytes).trimmed();
        }
    }
    const bool mariaPsm = p.driver == K::MariaDB && !mariaPackageUsesOracleSyntax(h);
    const auto mariaLoop = [mariaPsm](const QString &word) {
        return mariaPsm && (word == "WHILE" || word == "REPEAT" || word == "FOR");
    };
    // Find the outer END without treating strings, comments, nested routines or
    // END IF/LOOP/CASE as the end of this package. Only one definition is sent.
    QVector<QString> blocks;
    bool routineHeader = false, started = p.driver == K::MariaDB;
    int terminal = -1;
    for (int i = h.afterName; i < h.tokens.size(); ++i) {
        const auto w = word(i);
        if (!started) {
            if (raw(i) == ";" || w == "CREATE" || w == "ALTER" || w == "DROP" ||
                w == "GRANT" || w == "REVOKE")
                fail("包头声明前包含其他 SQL，请仅保留一个完整包定义");
            if (w == "AS" || w == "IS")
                started = true;
            continue;
        }
        if (blocks.isEmpty() && (w == "CREATE" || w == "ALTER" || w == "DROP" ||
                                 w == "GRANT" || w == "REVOKE"))
            fail("包编辑器一次只能保存一个包定义");
        if (w == "PROCEDURE" || w == "FUNCTION")
            routineHeader = true;
        else if (routineHeader && (w == "AS" || w == "IS")) {
            blocks << "ROUTINE";
            routineHeader = false;
        } else if (raw(i) == ";")
            routineHeader = false;
        else if (w == "BEGIN") {
            if (routineHeader) {
                blocks << "ROUTINE";
                routineHeader = false;
            }
            blocks << (blocks.isEmpty() && !mariaPsm ? QString("PACKAGE")
                                                    : QString("BEGIN"));
        } else if (w == "LOOP" || w == "CASE" ||
                   (w == "IF" && !(p.driver == K::MariaDB && raw(i + 1) == "(" &&
                                   word(i - 1) != "BEGIN" && raw(i - 1) != ";" &&
                                   word(i - 1) != "THEN" && word(i - 1) != "ELSE")) ||
                   (mariaLoop(w) && (raw(i - 1) == ";" || raw(i - 1) == ":" ||
                                    word(i - 1) == "BEGIN" || word(i - 1) == "THEN" ||
                                    word(i - 1) == "ELSE" || word(i - 1) == "DO")))
            blocks << w;
        else if (w == "END") {
            if (blocks.isEmpty()) {
                terminal = i;
                break;
            }
            const auto closed = blocks.takeLast();
            if (closed == "PACKAGE") {
                terminal = i;
                break;
            }
            if (!blocks.isEmpty() && blocks.last() == "ROUTINE" &&
                closed == "BEGIN")
                blocks.removeLast();
            if (word(i + 1) == "IF" || word(i + 1) == "LOOP" ||
                word(i + 1) == "CASE" || mariaLoop(word(i + 1)))
                ++i;
        }
    }
    if (terminal < 0)
        fail("包定义缺少完整的 END");
    int tail = terminal + 1;
    bool closingName = false;
    if (tail < h.tokens.size() &&
        (h.tokens[tail].kind == sql::TokenKind::Word ||
         h.tokens[tail].kind == sql::TokenKind::Identifier ||
         (p.driver == K::MariaDB &&
          h.tokens[tail].kind == sql::TokenKind::String &&
          raw(tail).startsWith('"')))) {
        // An optional closing package name must match the opening name.
        auto endName = identifierAt(h, tail, p.driver);
        if (p.driver == K::XuguDb && tail + 1 < h.tokens.size() &&
            raw(tail + 1) == ".") {
            if (endName != scope(p, n))
                fail("END 后的 Schema 不一致");
            tail += 2;
            endName = identifierAt(h, tail, p.driver);
        }
        if (!equal(endName, n.object))
            fail("END 后的包名不一致");
        closingName = true;
        ++tail;
    }
    if (tail < h.tokens.size() && raw(tail) == ";")
        ++tail;
    int end = h.bytes.size();
    if (tail < h.tokens.size() && raw(tail) == "/") {
        end = h.tokens[tail].begin;
        ++tail;
    }
    if (tail != h.tokens.size())
        fail("包定义结束后包含其他 SQL，请移除后保存");
    h.bytes.truncate(end);
    if ((gauss(p.driver) || p.driver == K::Kingbase) && !closingName)
        h.bytes.insert(h.tokens[terminal].end,
                       (" " + quoteIdentifier(n.object, p.driver)).toUtf8());
    h.bytes.replace(h.nameBegin, h.nameEnd - h.nameBegin,
                    qualified(p, n).toUtf8());
    return QString::fromUtf8(h.bytes).trimmed();
}
CatalogNode part(const CatalogNode &n, bool body) {
    auto out = n;
    out.kind = body ? "packageBody" : "packageSpec";
    out.name = body ? "包体" : "包头";
    out.expandable = false;
    out.key.clear();
    return out;
}
QString sourceText(const QString &text, const ConnectionProfile &p,
                   const CatalogNode &n) {
    const auto bytes = text.toUtf8();
    const auto parsed = sql::lex(
        std::string_view(bytes.constData(), bytes.size()), dialect(p.driver));
    const auto first = std::find_if(
        parsed.tokens.cbegin(), parsed.tokens.cend(),
        [](const auto &t) { return t.kind != sql::TokenKind::Comment; });
    if (first == parsed.tokens.cend())
        fail("包定义不可见、已加密或不存在");
    const auto word =
        QString::fromUtf8(bytes.mid(first->begin, first->end - first->begin))
            .toUpper();
    if (!parsed.diagnostics.empty()) {
        const auto candidate =
            word == "PACKAGE" ? "CREATE OR REPLACE " + text : text;
        if (!usesOracleSql(p.driver) || !header(candidate, p.driver).wrapped)
            fail("服务器返回的包源码无法完整读取");
    }
    if (word == "CREATE")
        return text;
    if (word == "PACKAGE") {
        auto source = bytes;
        source.insert(first->begin, "CREATE OR REPLACE ");
        return QString::fromUtf8(source);
    }
    if (word == "AS" || word == "IS") {
        auto source = bytes;
        source.insert(first->begin,
                      ("CREATE OR REPLACE " + packageKeyword(n.kind) + " " +
                       qualified(p, n) + " ")
                          .toUtf8());
        return QString::fromUtf8(source);
    }
    return "CREATE OR REPLACE " + packageKeyword(n.kind) + " " +
           qualified(p, n) + " AS\n" + text;
}
QString stripInternalEnd(const QString &text) {
    const auto bytes = text.toUtf8();
    const auto lexed =
        sql::lex(std::string_view(bytes.constData(), bytes.size()),
                 sql::Dialect::Oracle);
    QVector<sql::Token> tokens;
    for (const auto &t : lexed.tokens)
        if (t.kind != sql::TokenKind::Comment)
            tokens << t;
    if (tokens.isEmpty())
        fail("服务器返回了不完整的包目录源码");
    auto raw = [&](int i) {
        const auto t = tokens[i];
        return QString::fromUtf8(bytes.mid(t.begin, t.end - t.begin));
    };
    int last = tokens.size() - 1;
    if (raw(last) == ";")
        --last;
    if (last < 0 || raw(last).compare("END", Qt::CaseInsensitive) != 0)
        fail("服务器返回了未知的包目录格式，未生成可能丢失代码的定义");
    return QString::fromUtf8(bytes.left(tokens[last].begin)).trimmed();
}
QString postgresPackageSource(const QueryResult &r, const ConnectionProfile &p,
                              const CatalogNode &n) {
    const auto &row = r.rows[0];
    const bool body = n.kind == "packageBody";
    QString text = value(r, row,
                         body ? (p.driver == K::Kingbase || p.driver == K::UxDb
                                     ? "pkgbodysrc"
                                     : "pkgbodydeclsrc")
                              : "pkgspecsrc");
    const auto init =
        body ? value(r, row,
                     p.driver == K::Kingbase ? "pkginitsrc" : "pkgbodyinitsrc")
             : QString{};
    if (text.trimmed().isEmpty() && init.trimmed().isEmpty())
        fail("包头 / 包体不存在或源码不可见");
    const QRegularExpression wrapper("^\\s*PACKAGE\\s+DECLARE\\b",
                                     QRegularExpression::CaseInsensitiveOption);
    const auto match = wrapper.match(text);
    if (p.driver == K::UxDb && match.hasMatch())
        fail("服务器返回了尚未识别的优炫包内部格式，未生成可能丢失源码的定义");
    if (!match.hasMatch()) {
        // Some versions retain the complete original CREATE statement.
        if (!init.trimmed().isEmpty())
            fail("服务器返回的包源码格式无法完整合并初始化块，已取消读取");
        auto source = sourceText(text, p, n);
        if (!body && column(r, "pkgsecdef") >= 0) {
            auto h = header(source, p.driver);
            bool hasAuthid = false;
            for (int i = h.afterName; i < h.tokens.size(); ++i) {
                const auto word = tokenText(h, i).toUpper();
                if (word == "AS" || word == "IS")
                    break;
                hasAuthid |= word == "AUTHID" ||
                             (p.driver == K::UxDb && word == "SECURITY");
            }
            if (!hasAuthid) {
                h.bytes.insert(h.nameEnd, truth(value(r, row, "pkgsecdef"))
                                              ? " AUTHID DEFINER"
                                          : p.driver == K::GBase8c
                                              ? " AUTHID INVOKER"
                                              : " AUTHID CURRENT_USER");
                source = QString::fromUtf8(h.bytes);
            }
        }
        return source;
    }
    text = stripInternalEnd(text.mid(match.capturedEnd()));
    if (!init.trimmed().isEmpty()) {
        auto block = init;
        const QRegularExpression marker(
            "^\\s*INSTANTIATION\\b", QRegularExpression::CaseInsensitiveOption);
        const auto start = marker.match(block);
        if (start.hasMatch())
            block = block.mid(start.capturedEnd());
        text += '\n' + stripInternalEnd(block);
    }
    QString security;
    if (!body && column(r, "pkgsecdef") >= 0) {
        const auto flag = value(r, row, "pkgsecdef").toLower();
        security = (flag == "t" || flag == "true" || flag == "1")
                       ? " AUTHID DEFINER"
                   : p.driver == K::GBase8c ? " AUTHID INVOKER"
                                            : " AUTHID CURRENT_USER";
    }
    return "CREATE OR REPLACE " + packageKeyword(n.kind) + " " +
           qualified(p, n) + security + " AS\n" + text + "\nEND " +
           quoteIdentifier(n.object, p.driver) + ";";
}
void openTenBasePackageSource(const QueryResult &r, const ConnectionProfile &p,
                              SourceDefinition &d) {
    if (r.rows.size() != 1)
        fail("未能唯一定位 OpenTenBase 程序包");
    const auto &row = r.rows[0];
    const auto sourceColumn =
        column(r, d.node.kind == "packageBody" ? "pkgbodysrc" : "pkgheadersrc");
    if (sourceColumn < 0 || row.value(sourceColumn).isNull())
        fail("包头 / 包体不存在或源码不可见");
    const auto config = value(r, row, "pkgconfig").trimmed();
    if ((!config.isEmpty() && config != "{}") ||
        !value(r, row, "pkgcollation").isEmpty() ||
        value(r, row, "pkgaccesstype").toInt() != 0 ||
        value(r, row, "pkgaccessobject").toLongLong() != 0 ||
        truth(value(r, row, "pkgseriallyreuseable")) ||
        value(r, row, "pkgcost").toDouble() != -1 ||
        value(r, row, "pkgrows").toDouble() != -1)
        fail("此 OpenTenBase 包带有尚不能完整还原的创建属性，请使用原始 SQL "
             "维护，避免丢失权限或运行设置");
    for (const auto *field :
         {"oid", "pkgowner", "pkgsecdef", "pkgeditionable", "pkgissystem"}) {
        const auto index = column(r, field);
        if (index < 0 || row.value(index).isNull())
            fail("OpenTenBase 包目录缺少完整权限上下文");
        d.creationContext[field] = row[index].toString();
    }
    d.creationContext["packageSecurityDefiner"] =
        truth(value(r, row, "pkgsecdef"));
    d.creationContext["readOnlyDefinition"] =
        truth(value(r, row, "pkgissystem"));
    auto payload = row[sourceColumn].toString().trimmed().toUtf8();
    if (payload.contains('\0'))
        fail("服务器返回了无效的包源码编码");
    const auto lexed =
        sql::lex(std::string_view(payload.constData(), payload.size()),
                 sql::Dialect::PostgreSQL);
    if (!lexed.diagnostics.empty())
        fail("OpenTenBase 包源码无法完整读取");
    const auto last = std::find_if(
        lexed.tokens.crbegin(), lexed.tokens.crend(), [](const auto &token) {
            return token.kind != sql::TokenKind::Comment;
        });
    if (last != lexed.tokens.crend()) {
        const auto first = std::find_if(
            lexed.tokens.cbegin(), lexed.tokens.cend(), [](const auto &token) {
                return token.kind != sql::TokenKind::Comment;
            });
        if (QString::fromUtf8(
                payload.mid(first->begin, first->end - first->begin))
                .compare("WRAPPED", Qt::CaseInsensitive) == 0)
            fail("此 OpenTenBase 包使用未知包装格式，请使用完整原始定义维护");
        if (payload.mid(last->begin, last->end - last->begin) != ";")
            payload.insert(last->end, ";");
    }
    if (d.node.kind == "packageBody") {
        const auto init = value(r, row, "pkginitsrc").trimmed();
        if (!init.isEmpty() && !row[sourceColumn].toString().contains(init))
            fail("OpenTenBase 包初始化代码与实现不一致，请刷新后重试");
    }
    QString delimiter;
    for (const auto *candidate :
         {"$quesail$", "$ndg_package$", "$ndg_package_source$"})
        if (!payload.contains(candidate)) {
            delimiter = candidate;
            break;
        }
    if (delimiter.isEmpty())
        fail("无法为包定义选择完整源码结束符");
    d.sql =
        "CREATE OR REPLACE " +
        QString(truth(value(r, row, "pkgeditionable")) ? "EDITIONABLE "
                                                       : "NONEDITIONABLE ") +
        packageKeyword(d.node.kind) + " " + qualified(p, d.node) +
        (d.node.kind == "packageBody"        ? QString{}
         : truth(value(r, row, "pkgsecdef")) ? " AUTHID DEFINER"
                                             : " AUTHID CURRENT_USER") +
        " AS " + delimiter + "\n" + QString::fromUtf8(payload) + "\n" +
        delimiter + ";";
}
// IvorySQL stores ACCESSIBLE BY as a list of serialized AccessorItem nodes.
// Decode only the catalog shape defined by the supported server implementation.
QString ivoryAccessClause(const QString &serialized) {
    if (serialized.isEmpty())
        return {};
    static const QRegularExpression entry(QStringLiteral(
        R"ivy(\G\{ACCESSORITEM :unitname \(((?:"(?:\\[\s\S]|[^\\ (){}\t\n])*" ?){1,2})\) :unitkind ([0-5])\})ivy"));
    static const QRegularExpression identifier(QStringLiteral(
        R"ivy("((?:\\[\s\S]|[^\\ (){}\t\n])*)")ivy"));
    static const QRegularExpression escaped(QStringLiteral(R"ivy(\\([\s\S]))ivy"));
    const QStringList kinds{"FUNCTION ", "PROCEDURE ", "PACKAGE ",
                            "TRIGGER ", "TYPE ", ""};
    QStringList accessors;
    if (serialized.startsWith('(') && serialized.endsWith(')')) {
        int offset = 1;
        while (offset < serialized.size() - 1) {
            const auto match = entry.match(serialized, offset);
            if (!match.hasMatch())
                break;
            QStringList names;
            auto matches = identifier.globalMatch(match.captured(1));
            while (matches.hasNext()) {
                auto name = matches.next().captured(1);
                name.replace(escaped, QStringLiteral("\\1"));
                if (name.isEmpty())
                    fail("IvorySQL 包访问白名单包含无效名称");
                names << packageIdentifier(name, K::IvorySql);
            }
            accessors << kinds[match.captured(2).toInt()] + names.join('.');
            offset = match.capturedEnd();
            if (offset < serialized.size() && serialized.at(offset) == ' ')
                ++offset;
        }
        if (!accessors.isEmpty() && offset == serialized.size() - 1)
            return " ACCESSIBLE BY (" + accessors.join(", ") + ")";
    }
    fail("无法完整还原 IvorySQL 包访问白名单，请使用原始 SQL 管理包头");
}
void ivoryPackageSource(const QueryResult &r, const ConnectionProfile &p,
                        SourceDefinition &d) {
    if (r.rows.size() != 1)
        fail("未能唯一定位 IvorySQL 程序包");
    const auto &row = r.rows[0];
    const auto source = value(r, row, "package_source");
    if (source.trimmed().isEmpty() || source.contains(QChar(0)))
        fail("包头 / 包体不存在或完整源码不可见");
    for (const auto *field : {"package_oid", "owner_oid", "define_invok", "editable",
                             "use_collation", "package_owner"}) {
        const auto metadata = value(r, row, field);
        if (metadata.isEmpty())
            fail("IvorySQL 包目录缺少完整创建属性");
        d.creationContext[field] = metadata;
    }
    for (const auto *field : {"accesssource", "pkgacl"})
        d.creationContext[field] = value(r, row, field);
    const auto definer = truth(value(r, row, "define_invok"));
    const auto editionable = truth(value(r, row, "editable"));
    const bool body = d.node.kind == "packageBody";
    if (body)
        d.creationContext["body_oid"] = value(r, row, "body_oid");
    d.creationContext["packageSecurityDefiner"] = definer;
    d.creationContext["packageSourceOwner"] = value(r, row, "package_owner");
    if (d.node.schema == "sys" || d.node.schema == "pg_catalog" ||
        d.node.schema == "information_schema") {
        d.creationContext["readOnlyDefinition"] = true;
        d.creationContext["readOnlyReason"] = "IvorySQL 系统程序包仅支持查看定义";
    }
    QString delimiter;
    for (const auto *candidate : {"$quesail$", "$ndg_package$", "$ndg_package_source$"}) {
        if (source.contains(candidate))
            continue;
        delimiter = candidate;
        break;
    }
    if (delimiter.isEmpty())
        fail("无法为 IvorySQL 程序包选择源码引用符");
    auto attributes = body ? QString{} : QString(definer ? " AUTHID DEFINER" : " AUTHID CURRENT_USER");
    if (!body && truth(value(r, row, "use_collation")))
        attributes += " DEFAULT COLLATION USING_NLS_COMP";
    if (!body)
        attributes += ivoryAccessClause(value(r, row, "accesssource"));
    d.sql = "CREATE OR REPLACE " + QString(editionable ? "EDITIONABLE " : "NONEDITIONABLE ") +
            packageKeyword(d.node.kind) + " " + qualified(p, d.node) + attributes +
            " AS " + delimiter + source + delimiter + ";";
}
QString uxAccessor(Database &db, const ConnectionProfile &p,
                   const QString &entry, const Cancellation &cancel) {
    static const QHash<QChar, QString> types{{'f', "FUNCTION"},
                                             {'p', "PROCEDURE"},
                                             {'k', "PACKAGE"},
                                             {'r', "TRIGGER"},
                                             {'t', "TYPE"}};
    if (entry.size() < 3 || entry[1] != ' ')
        fail("无法识别优炫包访问白名单成员类型");
    auto kind = entry[0];
    if (kind >= '0' && kind <= '4')
        kind = QString("fpkrt")[kind.unicode() - '0'];
    if (!types.contains(kind))
        fail("无法识别优炫包访问白名单成员类型");
    const auto fields = entry.mid(2).split(' ');
    QString schema, name;
    if (fields.size() == 2 && !fields[0].isEmpty() && !fields[1].isEmpty()) {
        schema = fields[0];
        name = fields[1];
    } else {
        // The catalog stores a space-separated triple without quoting. Resolve
        // ambiguous boundaries only when an existing object identifies them
        // uniquely; never guess how spaces divide a future unit's name.
        QString from, field, filter;
        if (kind == 'f' || kind == 'p') {
            from = "ux_catalog.ux_proc v JOIN ux_catalog.ux_namespace n ON "
                   "n.oid=v.pronamespace";
            field = "v.proname";
            filter = " AND v.prokind='" + QString(kind) + "'";
        } else if (kind == 'k') {
            from = "ux_catalog.ux_pkg v JOIN ux_catalog.ux_namespace n ON "
                   "n.oid=v.pkgnamespace";
            field = "v.pkgname";
        } else if (kind == 'r') {
            from = "ux_catalog.ux_trigger v JOIN ux_catalog.ux_class c ON "
                   "c.oid=v.tgrelid JOIN ux_catalog.ux_namespace n ON "
                   "n.oid=c.relnamespace";
            field = "v.tgname";
        } else {
            from = "ux_catalog.ux_type v JOIN ux_catalog.ux_namespace n ON "
                   "n.oid=v.typnamespace";
            field = "v.typname";
        }
        const auto candidates =
            read(db,
                 "SELECT DISTINCT n.nspname," + field + " FROM " + from +
                     " WHERE (" + lit(QString(entry[0]) + " ", p.driver) +
                     " || n.nspname::text || ' ' || " + field +
                     "::text)=" + lit(entry, p.driver) + filter,
                 cancel, {2, 8192, 1024});
        if (candidates.rows.size() != 1)
            fail("访问白名单名称含空格，且无法唯一还原所属 Schema "
                 "和名称；请保留原始创建语句，未生成可能改变白名单的定义");
        schema = candidates.rows[0].value(0).toString();
        name = candidates.rows[0].value(1).toString();
    }
    if (schema.isEmpty() || name.isEmpty() || schema.contains(QChar(0)) ||
        name.contains(QChar(0)))
        fail("包访问白名单名称不完整");
    return types.value(kind) + " " + quoteIdentifier(schema, p.driver) + "." +
           quoteIdentifier(name, p.driver);
}
void uxPackageContext(Database &db, const QueryResult &r,
                      const ConnectionProfile &p, SourceDefinition &d,
                      const Cancellation &cancel) {
    d.sql = rewritePackageTarget(d.sql, p, d.node);
    d.creationContext["packageOid"] = value(r, r.rows[0], "oid");
    d.creationContext["packageOwner"] = value(r, r.rows[0], "pkgowner");
    d.creationContext["packageSecurityDefiner"] =
        truth(value(r, r.rows[0], "pkgsecdef"));
    if (d.node.kind == "packageBody")
        return;
    const auto config = value(r, r.rows[0], "pkgconfig").trimmed();
    d.creationContext["packageConfig"] = config;
    const auto h = header(d.sql, p.driver);
    bool hasSettings = false, hasAccessors = false;
    for (int i = h.afterName; i < h.tokens.size(); ++i) {
        const auto w = tokenText(h, i).toUpper();
        if (w == "AS" || w == "IS")
            break;
        hasSettings |= w == "SET";
        hasAccessors |=
            w == "ACCESSIBLE" &&
            tokenText(h, i + 1).compare("BY", Qt::CaseInsensitive) == 0;
    }
    if (!config.isEmpty() && config != "{}" && !hasSettings)
        fail("此包带有独立运行设置，但源码未保留设置声明，已停止编辑与导出");
    const auto oid = value(r, r.rows[0], "oid");
    if (!QRegularExpression("^[0-9]+$").match(oid).hasMatch())
        fail("无法确认优炫包目录 OID");
    const auto table = read(
        db,
        "SELECT c.oid FROM ux_catalog.ux_class c JOIN ux_catalog.ux_namespace "
        "n ON n.oid=c.relnamespace WHERE LOWER(n.nspname)='ux_catalog' AND "
        "LOWER(c.relname)='ux_accessible'",
        cancel, {1, 8192, 1024});
    if (table.rows.isEmpty())
        return;
    const auto access =
        read(db,
             "SELECT accessors::text FROM ux_catalog.ux_accessible WHERE "
             "unit_kind='k' AND unit_oid=" +
                 oid,
             cancel, {2, 1024 * 1024, 1024 * 1024});
    if (access.rows.size() > 1)
        fail("包访问白名单目录不唯一，已停止读取");
    const auto whitelist = access.rows.value(0).value(0).toString().trimmed();
    d.creationContext["packageAccessors"] = whitelist;
    if (!access.rows.isEmpty() && (whitelist.isEmpty() || whitelist == "{}"))
        fail("包访问白名单为空且无法生成等价声明，已停止编辑与导出");
    if (!whitelist.isEmpty() && whitelist != "{}" && !hasAccessors) {
        const auto entries = read(
            db,
            "SELECT 0 AS quesail_position,accessors::text AS quesail_value "
            "FROM ux_catalog.ux_accessible WHERE unit_kind='k' AND unit_oid=" +
                oid +
                " UNION ALL SELECT u.ordinality,u.member FROM "
                "ux_catalog.ux_accessible a,unnest(a.accessors) WITH "
                "ORDINALITY AS u(member,ordinality) WHERE a.unit_kind='k' AND "
                "a.unit_oid=" +
                oid + " ORDER BY quesail_position",
            cancel, {5001, 2 * 1024 * 1024, 1024 * 1024});
        if (entries.rows.size() < 2 || entries.rows[0].value(0).toInt() != 0 ||
            entries.rows[0].value(1).toString().trimmed() != whitelist)
            fail("包访问白名单在读取过程中发生变化，请刷新后重试");
        QStringList clauses;
        for (int i = 1; i < entries.rows.size(); ++i) {
            if (entries.rows[i].value(0).toInt() != i)
                fail("包访问白名单条目不完整，请刷新后重试");
            clauses << uxAccessor(db, p, entries.rows[i].value(1).toString(),
                                  cancel);
        }
        auto bytes = h.bytes;
        bytes.insert(h.nameEnd,
                     (" ACCESSIBLE BY (" + clauses.join(", ") + ")").toUtf8());
        d.sql = QString::fromUtf8(bytes);
    }
}
void oscarPackageContext(Database &db, const ConnectionProfile &p,
                         SourceDefinition &d, const Cancellation &cancel) {
    const bool body = d.node.kind == "packageBody";
    const auto r = read(
        db,
        "SELECT DISTINCT c.oid,c.relowner" +
            QString(body ? "" : ",s.prosecdef") +
            " FROM sys_class c JOIN sys_namespace n ON n.oid=c.relnamespace" +
            (body ? QString{}
                  : " LEFT JOIN sys_package_subprogram s ON s.objid=c.oid "
                    "AND s.ispublic") +
            " WHERE c.relkind='p' AND n.nspname=" +
            lit(d.node.schema, p.driver) +
            " AND c.relname=" + lit(d.node.object, p.driver),
        cancel, {2, 8192, 1024});
    if (r.rows.size() != 1)
        fail("神通包的目录或公开成员权限模式不唯一，请刷新后重试");
    d.creationContext["packageOid"] = r.rows[0].value(0).toString();
    d.creationContext["packageOwner"] = r.rows[0].value(1).toString();
    if (body)
        return;
    const auto h = header(d.sql, p.driver);
    bool authid = false;
    for (int i = h.afterName; i < h.tokens.size(); ++i) {
        const auto word = tokenText(h, i).toUpper();
        if (word == "AS" || word == "IS")
            break;
        authid |= word == "AUTHID";
    }
    if (r.rows[0].value(2).isNull()) {
        if (!authid)
            fail("此神通包没有可用于还原 AUTHID 的公开子程序，目录也未保留"
                 "原始权限声明；请在 SQL 编辑器中使用原始创建语句管理此包，"
                 "未生成可能改变权限的定义");
        return;
    }
    const auto definer = truth(r.rows[0].value(2).toString());
    d.creationContext["packageSecurityDefiner"] = definer;
    if (!authid) {
        auto bytes = h.bytes;
        bytes.insert(h.nameEnd,
                     definer ? " AUTHID DEFINER" : " AUTHID CURRENT_USER");
        d.sql = QString::fromUtf8(bytes);
    }
}

// Db2's compatibility source view stores complete CREATE statements, while
// routine compilation resolves unqualified names with recorded Schema/PATH.
void db2PackageContext(Database &db, const ConnectionProfile &p,
                       SourceDefinition &d, const Cancellation &cancel) {
    const auto modules =
        read(db,
             "SELECT MODULEID,OWNER,OWNERTYPE,CREATE_TIME,MODULETYPE FROM "
             "SYSCAT.MODULES WHERE MODULESCHEMA=" +
                 lit(d.node.schema, p.driver) +
                 " AND MODULENAME=" + lit(d.node.object, p.driver),
             cancel, {2, 8192, 2048});
    if (modules.rows.size() != 1 ||
        value(modules, modules.rows[0], "MODULETYPE") != "P")
        fail("Db2 PL/SQL 包目录已变化，请刷新后重试");
    for (const auto &key : {"MODULEID", "OWNER", "OWNERTYPE", "CREATE_TIME"})
        d.creationContext[QString("db2") + key] =
            value(modules, modules.rows[0], key);
    const auto contexts =
        read(db,
             "SELECT QUALIFIER,FUNC_PATH,DIALECT,MODULEROUTINEIMPLEMENTED "
             "FROM SYSCAT.ROUTINES WHERE ROUTINEMODULEID=" +
                 value(modules, modules.rows[0], "MODULEID"),
             cancel, {1000, 1024 * 1024, 65536});
    QString qualifier, path;
    bool unsupported = false;
    const QRegularExpression pathList(
        QStringLiteral(R"(^\s*"(?:[^"]|"")*"(?:\s*,\s*"(?:[^"]|"")*")*\s*$)"));
    for (const auto &row : contexts.rows) {
        const auto q = value(contexts, row, "QUALIFIER"),
                   f = value(contexts, row, "FUNC_PATH");
        if ((value(contexts, row, "DIALECT") != "PL/SQL" &&
             !(value(contexts, row, "DIALECT") == "DB2 SQL PL" &&
               value(contexts, row, "MODULEROUTINEIMPLEMENTED") == "N")) ||
            q.isEmpty() || !pathList.match(f).hasMatch() ||
            (!qualifier.isEmpty() && (q != qualifier || f != path)))
            unsupported = true;
        qualifier = q;
        path = f;
    }
    d.creationContext["db2Qualifier"] = qualifier;
    d.creationContext["db2Path"] = path;
    if (unsupported) {
        d.creationContext["readOnlyDefinition"] = true;
        d.creationContext["readOnlyReason"] =
            "包内成员的编译设置无法统一还原，仅支持查看源码";
    }
}

} // namespace

bool usesOraclePackages(K k) { return oracle(k); }
bool supportsPackageCompile(K k) {
    return oracle(k) || k == K::Firebird || k == K::GBase8s ||
           usesTranswarpWarehouse(k) || k == K::XuguDb || usesGaussWireCatalog(k) || k == K::OpenTenBase || k == K::IvorySql || k == K::OpenGauss || k == K::GaussDb || usesRenamedPostgresCatalog(k);
}
bool supportsPackageBodyDrop(K k) {
    return supportsPackages(k) && k != K::XuguDb && k != K::GBase8c && !transwarp(k);
}
bool supportsPackages(K k) {
    return oracle(k) || k == K::MariaDB || k == K::Firebird || gauss(k) ||
           k == K::Kingbase || k == K::XuguDb || k == K::GBase8s ||
           k == K::UxDb || k == K::OpenTenBase || k == K::IvorySql ||
           transwarp(k);
}
bool packageFolderParent(const ConnectionProfile &p, const CatalogNode &n) {
    if (transwarp(p.driver))
        return n.kind == "schema" || n.kind == "database";
    return supportsPackages(p.driver) &&
           (p.driver == K::MariaDB || p.driver == K::Firebird ||
                    p.driver == K::GoldenDb
                ? n.kind == "database"
                : n.kind == "schema");
}
void verifyPackageWriteScope(Database &db, const ConnectionProfile &p,
                             const CatalogNode &n, const Cancellation &cancel) {
    identity(p, n);
    verifyOpenTenBaseMode(db, p, cancel);
    if (p.driver == K::HighGo) {
        const auto modes = read(db,
            "SELECT setting FROM pg_catalog.pg_settings "
            "WHERE name IN ('rp_compatible_level','ivorysql.compatible_mode') "
            "ORDER BY CASE WHEN name='rp_compatible_level' THEN 0 ELSE 1 END",
            cancel, {2,8192,512});
        const auto mode = modes.rows.value(0).value(0).toString().toLower();
        if (QStringList{"pg","postgresql","mysql"}.contains(mode))
            fail("当前瀚高会话使用 " + mode + " 兼容模式。程序包 DDL 需要 Oracle 兼容模式。");
    }
    if (usesRenamedPostgresCatalog(p.driver))
        requirePostgresJdbcDatabase(db, n.database.isEmpty() ? p.database : n.database, cancel, p.driver);
    if (p.driver == K::IvorySql && !ivorySqlPackageMode(db, cancel))
        fail("IvorySQL 包管理需要 UTF8、Oracle 模式和默认标识符大小写互换设置");
    if (p.driver == K::MogDb && !mogDbPackageMode(db, cancel))
        fail("MogDB 包管理需要 Oracle 兼容模式数据库");
    if (p.driver == K::PolarDbPostgres || p.driver == K::GoldenDb)
        read(db, "SELECT owner FROM all_source WHERE 1=0", cancel,
             {1, 8192, 2048});
    if (p.driver == K::XuguDb || p.driver == K::GBase8s || p.driver == K::MogDb)
        verifyPackageDatabase(db, p.driver, n, cancel);
    if (p.driver == K::IvorySql && (n.schema == "sys" || n.schema == "pg_catalog" ||
                                    n.schema == "information_schema"))
        fail("IvorySQL 系统程序包仅支持查看定义");
    if (p.driver == K::GBase8s) {
        const auto current =
            read(db, "SELECT USER FROM systables WHERE tabid=1", cancel,
                 {1, 8192, 1024});
        if (current.rows.size() != 1 ||
            current.rows[0].value(0).toString().trimmed() != n.schema)
            fail("GBase 8s 包 DDL 不支持 Schema "
                 "前缀，请使用包所属用户连接后再创建、修改或删除");
    }
}
QString packageKeyword(const QString &kind) {
    return kind == "packageBody" ? "PACKAGE BODY" : "PACKAGE";
}
QString packageTemplate(const ConnectionProfile &p, const CatalogNode &n) {
    identity(p, n);
    const auto name = qualified(p, n);
    if (p.driver == K::Firebird)
        return "CREATE " + packageKeyword(n.kind) + " " + name +
               "\nAS\nBEGIN\n    " +
               (n.kind == "packageBody"
                    ? QString("PROCEDURE run AS\n    BEGIN\n    END")
                    : QString("PROCEDURE run;")) +
               "\nEND";
    if (p.driver == K::MariaDB && n.tableProperties.value("mariaPackagePsm").toBool()) {
        const auto declaration = "PROCEDURE run(IN p_value INT)";
        if (n.kind == "packageBody")
            return "CREATE PACKAGE BODY " + name + "\n    " + declaration +
                   "\n    BEGIN\n        SELECT p_value;\n    END;\nEND;";
        return "CREATE PACKAGE " + name + "\n    " + declaration + ";\nEND;";
    }
    const auto type = p.driver == K::MariaDB || p.driver == K::GBase8s ||
                              p.driver == K::UxDb || transwarp(p.driver)
                          ? QString("INT")
                          : QString("NUMBER");
    const auto finish = "END" +
                        ((gauss(p.driver) || p.driver == K::Kingbase)
                             ? " " + quoteIdentifier(n.object, p.driver)
                             : QString{}) +
                        ";";
    if (n.kind == "packageBody")
        return "CREATE PACKAGE BODY " + name +
               " AS\n    PROCEDURE run(p_value IN " + type +
               ") AS\n    BEGIN\n        NULL;\n    END run;\n" + finish;
    return "CREATE PACKAGE " + name + " AS\n    PROCEDURE run(p_value IN " +
           type + ");\n" + finish;
}
bool ivorySqlPackageMode(Database &db, const Cancellation &cancel) {
    const auto mode = read(db,
        "SELECT current_setting('ivorysql.compatible_mode', true), "
        "current_setting('ivorysql.enable_case_switch', true), "
        "current_setting('ivorysql.identifier_case_switch', true), "
        "current_setting('server_encoding'), "
        "to_regclass('pg_catalog.pg_package_body') IS NOT NULL",
        cancel, {1, 8192, 512});
    if (mode.rows.size() != 1)
        return false;
    const auto &row = mode.rows[0];
    return row.value(0).toString() == "oracle" && row.value(1).toString() == "on" &&
           row.value(2).toString() == "interchange" && row.value(3).toString() == "UTF8" &&
           truth(row.value(4).toString());
}
bool mogDbPackageMode(Database &db, const Cancellation &cancel) {
    const auto mode = read(db, "SELECT version(),current_setting('sql_compatibility')",
                           cancel, {1, 8192, 2048});
    return mode.rows.size() == 1 &&
           mode.rows[0].value(0).toString().contains("MogDB", Qt::CaseInsensitive) &&
           mode.rows[0].value(1).toString().compare("A", Qt::CaseInsensitive) == 0;
}
std::optional<HighGoPackageCatalog> highGoPackageCatalog(Database &db, const Cancellation &cancel) {
    const auto result = read(db,
        "SELECT pg_catalog.to_regclass('pg_catalog.pg_package') IS NOT NULL "
        "AND pg_catalog.to_regclass('pg_catalog.pg_package_body') IS NOT NULL, "
        "pg_catalog.to_regclass('pg_catalog.ora_package') IS NOT NULL "
        "AND pg_catalog.to_regclass('pg_catalog.ora_package_body') IS NOT NULL",
        cancel, {1, 8192, 512});
    const auto row = result.rows.value(0);
    if (truth(row.value(0).toString()))
        return HighGoPackageCatalog{"pg_catalog.pg_package", "pg_catalog.pg_package_body",
                                    "bodysrc", "define_invok", true};
    if (truth(row.value(1).toString()))
        return HighGoPackageCatalog{"pg_catalog.ora_package", "pg_catalog.ora_package_body",
                                    "body_src", "invok_define"};
    return {};
}

static QString highGoPackageScope(const HighGoPackageCatalog &catalog, const CatalogNode &node) {
    return " FROM " + catalog.table + " p JOIN pg_catalog.pg_namespace n "
           "ON n.oid=p.pkgnamespace WHERE n.nspname=" + lit(node.schema, K::HighGo);
}

static QString highGoPackageDefinitionSql(const HighGoPackageCatalog &catalog, const CatalogNode &node) {
    const QString names = ",pg_catalog.quote_ident(n.nspname),pg_catalog.quote_ident(p.pkgname)";
    if (node.kind == "packageBody")
        return "SELECT (SELECT b." + catalog.bodySource + " FROM " + catalog.bodyTable +
               " b WHERE b.pkgoid=p.oid)" + names + highGoPackageScope(catalog, node) +
               " AND p.pkgname=" + lit(node.object, K::HighGo);
    return "SELECT p.pkgsrc,p.editable,p." + catalog.definer + ",p.accesssource::text," +
           (catalog.hasCollation ? "p.use_collation" : "false") + names +
           highGoPackageScope(catalog, node) + " AND p.pkgname=" + lit(node.object, K::HighGo);
}

QString packageDefinitionSql(const ConnectionProfile &p, const CatalogNode &n) {
    identity(p, n);
    const auto body = n.kind == "packageBody";
    if (transwarp(p.driver))
        return "SELECT "
               "package_name,database_name,full_text,package_body,owner_name,"
               "owner_type,create_time FROM "
               "system.packages_v WHERE LOWER(database_name)=LOWER(" +
               lit(scope(p, n), p.driver) + ") AND LOWER(package_name)=LOWER(" +
               lit(n.object, p.driver) + ")";
    if (p.driver == K::PolarDbPostgres || p.driver == K::GoldenDb)
        return "SELECT line,text,owner FROM all_source WHERE " +
               QString(p.driver == K::PolarDbPostgres ? "schema_name"
                                                      : "owner") +
               "=" + lit(scope(p, n), p.driver) +
               " AND name=" + lit(n.object, p.driver) +
               " AND type=" + lit(body ? "PACKAGE BODY" : "PACKAGE", p.driver) +
               " ORDER BY line";
    if (p.driver == K::MariaDB)
        return "SHOW CREATE " + packageKeyword(n.kind) + " " + qualified(p, n);
    if (p.driver == K::Firebird)
        return "SELECT "
               "RDB$PACKAGE_HEADER_SOURCE,RDB$PACKAGE_BODY_SOURCE,RDB$VALID_"
               "BODY_FLAG FROM RDB$PACKAGES WHERE RDB$PACKAGE_NAME=" +
               lit(n.object, p.driver);
    if (p.driver == K::GBase8s)
        return "SELECT b.seqno,b.data,p.procid FROM sysprocedures p JOIN "
               "sysprocbody b ON b.procid=p.procid WHERE p.owner=" +
               lit(n.schema, p.driver) +
               " AND p.procname=" + lit(n.object, p.driver) +
               " AND p.isproc='p' AND p.type=" + (body ? "2" : "1") +
               " AND b.datakey='T' ORDER BY p.procid,b.seqno";
    if (p.driver == K::XuguDb)
        return "SELECT TO_CHAR(p.SPEC) AS SPEC,TO_CHAR(p.BODY) AS "
               "BODY,p.VALID,p.ALL_OK,p.CREATE_TIME,p.COMMENTS" +
               xuguCatalog(n) + " AND p.PACK_NAME=" + lit(n.object, p.driver);
    if (p.driver == K::Oscar)
        return "SELECT line,text FROM all_source WHERE owner=" +
               lit(n.schema, p.driver) +
               " AND name=" + lit(n.object, p.driver) +
               " AND type=" + lit(body ? "PACKAGEBODY" : "PACKAGE", p.driver) +
               " ORDER BY line";
    if (p.driver == K::HighGo)
        return highGoPackageDefinitionSql(
            {"pg_catalog.pg_package", "pg_catalog.pg_package_body", "bodysrc", "define_invok", true}, n);
    if (p.driver == K::IvorySql)
        return "SELECT p.oid AS package_oid,p.pkgowner AS owner_oid,"
               "pg_catalog.pg_get_userbyid(p.pkgowner) AS package_owner,"
               "p.define_invok,p.editable,p.use_collation,p.accesssource::text,"
               "p.pkgacl::text,b.oid AS body_oid," +
               QString(body ? "b.bodysrc" : "p.pkgsrc") + " AS package_source " +
               "FROM pg_catalog.pg_package p JOIN pg_catalog.pg_namespace n "
               "ON n.oid=p.pkgnamespace LEFT JOIN pg_catalog.pg_package_body b "
               "ON b.pkgoid=p.oid WHERE n.nspname=" + lit(n.schema, p.driver) +
               " AND p.pkgname=" + lit(n.object, p.driver);
    if (p.driver == K::OpenTenBase)
        return "SELECT "
               "p.oid,p.pkgowner,p.pkgsecdef,p.pkgeditionable,p."
               "pkgseriallyreuseable,"
               "p.pkgcollation,p.pkgaccesstype,p.pkgaccessobject,p.pkgissystem,"
               "p.pkgconfig,"
               "p.pkgcost,p.pkgrows,p.pkgheadersrc,p.pkgbodysrc,p.pkginitsrc "
               "FROM "
               "pg_catalog.pg_package p JOIN pg_catalog.pg_namespace n ON "
               "n.oid=p.pkgnamespace "
               "WHERE n.nspname=" +
               lit(n.schema, p.driver) +
               " AND p.pkgname=" + lit(n.object, p.driver);
    if (postgresPackages(p.driver))
        return QString(p.driver == K::Vastbase ? "SELECT p.oid,p.* FROM "
                       : p.driver == K::UxDb
                           ? "SELECT p.oid,p.pkgowner,p.pkgsecdef,p.pkgconfig,"
                             "p.pkgflag,p.pkgspecsrc,p.pkgbodysrc FROM "
                           : "SELECT p.* FROM ") +
               postgresPackageTable(p.driver) + " p JOIN " +
               postgresNamespaceTable(p.driver) +
               " n ON n.oid=p.pkgnamespace WHERE n.nspname=" +
               lit(n.schema, p.driver) +
               " AND p.pkgname=" + lit(n.object, p.driver);
    return "SELECT text FROM " + oracleSources(p.driver) + " WHERE " +
           (p.driver == K::Db2 ? QString("\"SCHEMA\"")
                               : oracleScope(p.driver)) +
           "=" + lit(n.schema, p.driver) +
           " AND name=" + lit(n.object, p.driver) +
           " AND type=" + lit(body ? "PACKAGE BODY" : "PACKAGE", p.driver) +
           (p.driver == K::YashanDb || p.driver == K::Db2
                ? QString{}
                : QString(" ORDER BY line"));
}
QString packageDropSql(const ConnectionProfile &p, const CatalogNode &n) {
    identity(p, n);
    if (n.kind == "packageBody" && !supportsPackageBodyDrop(p.driver))
        fail("此数据库仅支持删除整个包，不能单独删除包体");
    if (n.kind=="packageBody" && p.driver==K::OpenTenBase)
        return "-- 在事务中用现有包规范重新创建 " + qualified(p,n) +
               "\n-- 核对包 OID、所有者、授权与包规范，再提交包体移除。";
    return (transwarp(p.driver) ? QString("DROP PLSQL ") : QString("DROP ")) +
           packageKeyword(n.kind) + " " + qualified(p, n);
}
QString packageCompileSql(const ConnectionProfile &p, const CatalogNode &n) {
    identity(p, n);
    if (p.driver == K::GBase8s)
        return "-- 在 Oracle 兼容模式中读取并重新编译 "+packageKeyword(n.kind)+" "+qualified(p,n);
    if (p.driver == K::Firebird)
        return "-- 读取完整 Firebird 源码，并在同一事务中重编译 " + packageKeyword(n.kind) + " " + qualified(p,n);
    if (p.driver == K::Db2)
        return "CALL SYSPROC.ADMIN_REVALIDATE_DB_OBJECTS('MODULE', " +
            lit(n.schema, p.driver) + ", " + lit(n.object, p.driver) + ")";
    if (usesTranswarpWarehouse(p.driver))
        return "-- 读取并重新应用当前定义以编译 " + packageKeyword(n.kind) + " " + qualified(p,n);
    if (p.driver == K::IvorySql || p.driver == K::UxDb || p.driver == K::GBase8c)
        return "-- 通过事务内验证并回滚 " + packageKeyword(n.kind) + " " + qualified(p,n);
    if (p.driver==K::OpenGauss || p.driver==K::GaussDb || p.driver==K::Kingbase)
        return "ALTER PACKAGE "+qualified(p,n)+" COMPILE"+
            (n.kind=="packageBody" ? " BODY" : n.kind=="packageSpec" ? " SPECIFICATION" : "");
    if (p.driver == K::XuguDb) {
        if (n.kind=="packageBody")
            return "-- 读取并重新应用现有包体定义以重新编译 "+qualified(p,n);
        return "ALTER PACKAGE " + qualified(p, n) + " RECOMPILE";
    }
    if (p.driver == K::Vastbase || p.driver == K::OpenTenBase)
        return "ALTER PACKAGE " + qualified(p, n) + " COMPILE " +
               (n.kind == "packageBody"   ? "BODY"
                : n.kind == "packageSpec" ? "SPECIFICATION"
                                          : "PACKAGE") +
               (p.driver == K::OpenTenBase ? " REUSE SETTINGS" : "");
    if (p.driver == K::GoldenDb || p.driver==K::PolarDbPostgres)
        return "ALTER PACKAGE " + qualified(p,n) + " COMPILE" +
               (n.kind == "packageBody" ? " BODY" : n.kind == "packageSpec" ? " SPECIFICATION" : "");
    if (!supportsPackageCompile(p.driver))
        fail("此数据库通过保存定义编译包，不提供独立编译命令");
    return "ALTER PACKAGE " + qualified(p, n) + " COMPILE" +
           (p.driver == K::Dameng     ? QString{}
            : n.kind == "packageBody" ? " BODY"
            : n.kind == "packageSpec" ? " SPECIFICATION"
                                      : " PACKAGE") +
           (p.driver == K::Dameng || p.driver == K::SunDb ||
                    p.driver == K::Oscar
                ? QString{}
                : QString(" REUSE SETTINGS"));
}

void requirePolarPackageVersion(Database& db,const Cancellation& cancel,const QString& minimum,const QString& operation) {
    const auto version=read(db,"SHOW polardb_version",cancel,{1,8192,2048}).rows.value(0).value(0).toString();
    static const QRegularExpression release(R"((?<![0-9.])[0-9]+(?:\.[0-9]+){5}(?![0-9.]))");
    const auto active=QVersionNumber::fromString(release.match(version).captured());
    if (active.isNull() || active<QVersionNumber::fromString(minimum))
        fail(operation+"需要 PolarDB Oracle 兼容版 "+minimum+" 或更高版本。");
}
QString rewritePackageTarget(const QString &sql, const ConnectionProfile &p,
                             const CatalogNode &n) {
    auto h = header(sql, p.driver);
    auto raw = [&](int i) {
        const auto t = h.tokens[i];
        return QString::fromUtf8(h.bytes.mid(t.begin, t.end - t.begin));
    };
    int last = h.tokens.size() - 1;
    if (last >= 0 && raw(last) == "/")
        --last;
    if (last >= 0 && raw(last) == ";")
        --last;
    int closeBegin = last;
    if (p.driver == K::XuguDb && last >= 3 && raw(last - 1) == "." &&
        raw(last - 3).compare("END", Qt::CaseInsensitive) == 0)
        closeBegin = last - 2;
    if (closeBegin > 0 &&
        raw(closeBegin - 1).compare("END", Qt::CaseInsensitive) == 0) {
        const auto closing = identifierAt(h, last, p.driver);
        if ((closing == h.name ||
             (p.driver == K::UxDb &&
              h.tokens[last].kind == sql::TokenKind::Word &&
              closing.compare(h.name, Qt::CaseInsensitive) == 0)) &&
            (closeBegin == last || h.schema.isEmpty() ||
             identifierAt(h, closeBegin, p.driver) == h.schema))
            h.bytes.replace(h.tokens[closeBegin].begin,
                            h.tokens[last].end - h.tokens[closeBegin].begin,
                            (closeBegin == last
                                 ? packageCatalogIdentifier(n.object,p.driver,n.tableProperties.value("highGoBarePackageName"))
                                 : qualified(p, n))
                                .toUtf8());
    }
    h.bytes.replace(h.nameBegin, h.nameEnd - h.nameBegin,
                    qualified(p, n).toUtf8());
    return QString::fromUtf8(h.bytes);
}
QString preparePackageSql(const QString &sql, const ConnectionProfile &p,
                          const CatalogNode &n, bool replace) {
    identity(p, n);
    auto statement = normalized(sql, p, n);
    auto h = header(statement, p.driver);
    const auto verb =
        p.driver == K::Firebird
            ? (replace ? (n.kind == "packageBody" ? "RECREATE" : "ALTER")
                       : "CREATE")
            : (replace ? "CREATE OR REPLACE" : "CREATE");
    h.bytes.replace(h.begin, h.verbEnd - h.begin, verb);
    return QString::fromUtf8(h.bytes);
}
CatalogResult loadPackageCatalog(Database &db, const ConnectionProfile &p,
                                 const CatalogNode &n,
                                 const Cancellation &cancel) {
    CatalogResult out;
    const auto highGo = p.driver == K::HighGo ? highGoPackageCatalog(db, cancel) : std::nullopt;
    if (p.driver == K::HighGo && !highGo)
        return out;
    verifyOpenTenBaseMode(db, p, cancel);
    if (p.driver == K::IvorySql && !ivorySqlPackageMode(db, cancel))
        fail("IvorySQL 包管理需要 UTF8、Oracle 模式和默认标识符大小写互换设置");
    if (p.driver == K::MogDb && !mogDbPackageMode(db, cancel))
        fail("MogDB 包管理需要 Oracle 兼容模式数据库");
    if ((p.driver == K::XuguDb || p.driver == K::GBase8s || p.driver == K::MogDb) &&
        (n.kind == "packages" || isPackageObject(n.kind)))
        verifyPackageDatabase(db, p.driver, n, cancel);
    if (n.kind == "package") {
        identity(p, n);
        out.nodes << part(n, false);
        auto b = part(n, true);
        b.detail.clear();
        QString sql;
        if (highGo)
            sql = "SELECT (SELECT b.oid FROM " + highGo->bodyTable + " b WHERE b.pkgoid=p.oid)" +
                  highGoPackageScope(*highGo, n) + " AND p.pkgname=" + lit(n.object, p.driver);
        else if (transwarp(p.driver))
            sql = "SELECT package_name FROM system.packages_v WHERE "
                  "LOWER(database_name)=LOWER(" +
                  lit(scope(p, n), p.driver) +
                  ") AND LOWER(package_name)=LOWER(" + lit(n.object, p.driver) +
                  ")" +
                  " AND package_body IS NOT NULL AND "
                  "LENGTH(TRIM(package_body))>0";
        else if (p.driver == K::Db2 || p.driver == K::PolarDbPostgres ||
                 p.driver == K::GoldenDb)
            sql = "SELECT DISTINCT name FROM " + oracleSources(p.driver) +
                  " WHERE " +
                  QString(p.driver == K::Db2               ? "\"SCHEMA\""
                          : p.driver == K::PolarDbPostgres ? "schema_name"
                                                           : "owner") +
                  "=" + lit(scope(p, n), p.driver) +
                  " AND name=" + lit(n.object, p.driver) +
                  " AND type='PACKAGE BODY'";
        else if (p.driver == K::Oscar)
            sql = "SELECT DISTINCT name FROM all_source WHERE owner=" +
                  lit(n.schema, p.driver) +
                  " AND name=" + lit(n.object, p.driver) +
                  " AND type='PACKAGEBODY'";
        else if (oracle(p.driver))
            sql = "SELECT object_name,status FROM " + oracleObjects(p.driver) +
                  " WHERE " + oracleScope(p.driver) + "=" +
                  lit(n.schema, p.driver) +
                  " AND object_name=" + lit(n.object, p.driver) +
                  " AND object_type='PACKAGE BODY'";
        else if (p.driver == K::MariaDB)
            sql = "SHOW PACKAGE BODY STATUS WHERE Db=" +
                  lit(scope(p, n), p.driver) +
                  " AND Name=" + lit(n.object, p.driver);
        else if (p.driver == K::GBase8s)
            sql = "SELECT procname FROM sysprocedures WHERE owner=" +
                  lit(n.schema, p.driver) +
                  " AND procname=" + lit(n.object, p.driver) +
                  " AND isproc='p' AND type=2";
        else if (p.driver == K::IvorySql)
            sql = "SELECT b.oid FROM pg_catalog.pg_package_body b "
                  "JOIN pg_catalog.pg_package p ON p.oid=b.pkgoid "
                  "JOIN pg_catalog.pg_namespace n ON n.oid=p.pkgnamespace "
                  "WHERE n.nspname=" + lit(n.schema, p.driver) +
                  " AND p.pkgname=" + lit(n.object, p.driver);
        else if (p.driver == K::Firebird)
            sql = "SELECT RDB$VALID_BODY_FLAG FROM RDB$PACKAGES WHERE "
                  "RDB$PACKAGE_NAME=" +
                  lit(n.object, p.driver) +
                  " AND RDB$PACKAGE_BODY_SOURCE IS NOT NULL";
        else if (p.driver == K::XuguDb)
            sql = "SELECT CASE WHEN LENGTH(p.BODY)>0 THEN 1 ELSE 0 END AS "
                  "quesail_body_exists" +
                  xuguCatalog(n) +
                  " AND p.PACK_NAME=" + lit(n.object, p.driver);
        else if (postgresPackages(p.driver)) {
            const auto bodyColumn = p.driver == K::Kingbase ||
                                            p.driver == K::UxDb ||
                                            p.driver == K::OpenTenBase
                                        ? QString("pkgbodysrc")
                                        : QString("pkgbodydeclsrc");
            auto predicate =
                p.driver == K::OpenTenBase
                    ? QString("p.pkgbodysrc IS NOT NULL")
                    : "LENGTH(TRIM(COALESCE(p." + bodyColumn + ",'')))>0";
            if (p.driver != K::UxDb && p.driver != K::OpenTenBase)
                predicate +=
                    " OR LENGTH(TRIM(COALESCE(p." +
                    QString(p.driver == K::Kingbase ? "pkginitsrc"
                                                    : "pkgbodyinitsrc") +
                    ",'')))>0";
            sql = "SELECT CASE WHEN " + predicate +
                  " THEN 1 ELSE 0 END AS quesail_body_exists FROM " +
                  postgresPackageTable(p.driver) + " p JOIN " +
                  postgresNamespaceTable(p.driver) +
                  " n ON n.oid=p.pkgnamespace WHERE n.nspname=" +
                  lit(n.schema, p.driver) +
                  " AND p.pkgname=" + lit(n.object, p.driver);
        } else
            sql = packageDefinitionSql(p, b);
        const auto r = read(db, sql, cancel, {2, 8 * 1024 * 1024, 1024 * 1024});
        bool exists = !r.rows.isEmpty() && (!highGo || !r.rows[0].value(0).isNull());
        if (exists && oracle(p.driver) && p.driver != K::Oscar)
            b.detail = value(r, r.rows[0], "status");
        if (exists && p.driver == K::Firebird && !r.rows[0].value(0).isNull())
            b.detail =
                truth(r.rows[0].value(0).toString()) ? "VALID" : "INVALID";
        if (exists && (postgresPackages(p.driver) || p.driver == K::XuguDb))
            exists = truth(value(r, r.rows[0], "quesail_body_exists"));
        if (exists)
            out.nodes << b;
        else if (p.driver == K::MariaDB) {
            // The body draft should use the same dialect as the existing spec.
            try {
                const auto spec = readPackageDefinition(db, p, out.nodes.front(), cancel);
                out.nodes.front().tableProperties["mariaPackagePsm"] =
                    !mariaOracleSqlMode(spec.sqlMode);
            } catch (const std::exception &) {
                if (cancel->load())
                    out.cancelled = true;
            }
        }
        return out;
    }
    if (n.kind != "packages" || !supportsPackages(p.driver))
        return out;
    QString sql;
    if (highGo)
        sql = "SELECT p.pkgname,pg_catalog.quote_ident(n.nspname),pg_catalog.quote_ident(p.pkgname)" +
              highGoPackageScope(*highGo, n) + " ORDER BY p.pkgname";
    else if (transwarp(p.driver))
        sql = "SELECT package_name FROM system.packages_v WHERE "
              "LOWER(database_name)=LOWER(" +
              lit(scope(p, n), p.driver) + ") ORDER BY package_name";
    else if (p.driver == K::PolarDbPostgres || p.driver == K::GoldenDb)
        sql =
            "SELECT DISTINCT name FROM all_source WHERE " +
            QString(p.driver == K::PolarDbPostgres ? "schema_name" : "owner") +
            "=" + lit(scope(p, n), p.driver) +
            " AND type='PACKAGE' ORDER BY name";
    else if (oracle(p.driver))
        sql = "SELECT object_name,status FROM " + oracleObjects(p.driver) +
              " WHERE " + oracleScope(p.driver) + "=" +
              lit(n.schema, p.driver) +
              " AND object_type='PACKAGE' ORDER BY object_name";
    else if (p.driver == K::MariaDB)
        sql = "SHOW PACKAGE STATUS WHERE Db=" + lit(scope(p, n), p.driver);
    else if (p.driver == K::IvorySql)
        sql = "SELECT p.pkgname FROM pg_catalog.pg_package p "
              "JOIN pg_catalog.pg_namespace n ON n.oid=p.pkgnamespace "
              "WHERE n.nspname=" + lit(n.schema, p.driver) + " ORDER BY p.pkgname";
    else if (p.driver == K::Firebird)
        sql = "SELECT TRIM(TRAILING FROM RDB$PACKAGE_NAME),RDB$VALID_BODY_FLAG FROM "
              "RDB$PACKAGES WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY "
              "RDB$PACKAGE_NAME";
    else if (p.driver == K::XuguDb)
        sql = "SELECT p.PACK_NAME,CASE WHEN p.VALID AND p.ALL_OK THEN 'VALID' "
              "ELSE 'INVALID' END" +
              xuguCatalog(n) + " ORDER BY p.PACK_NAME";
    else if (p.driver == K::GBase8s)
        sql = "SELECT procname FROM sysprocedures WHERE owner=" +
              lit(n.schema, p.driver) +
              " AND isproc='p' AND type=1 ORDER BY procname";
    else
        sql = "SELECT p.pkgname,p.oid FROM " + postgresPackageTable(p.driver) +
              " p JOIN " + postgresNamespaceTable(p.driver) +
              " n ON n.oid=p.pkgnamespace WHERE n.nspname=" +
              lit(n.schema, p.driver) + " ORDER BY p.pkgname";
    const auto r = read(db, sql, cancel, {1000, 4 * 1024 * 1024, 65536}, true);
    out.truncated = r.truncated;
    for (const auto &row : r.rows) {
        auto node = n;
        node.kind = "package";
        node.name = node.object =
            (p.driver == K::MariaDB ? value(r, row, "Name")
                                    : row.value(0).toString());
        node.key.clear();
        if (highGo) {
            node.tableProperties["highGoBarePackageSchema"] = row.value(1);
            node.tableProperties["highGoBarePackageName"] = row.value(2);
        }
        node.detail =
            (oracle(p.driver) && p.driver != K::Oscar) || p.driver == K::XuguDb
                ? row.value(1).toString()
                : QString{};
        node.expandable = true;
        out.nodes << node;
    }
    return out;
}
SourceDefinition readPackageDefinition(Database &db, const ConnectionProfile &p,
                                       const CatalogNode &n,
                                       const Cancellation &cancel) {
    identity(p, n);
    verifyOpenTenBaseMode(db, p, cancel);
    if (p.driver == K::IvorySql && !ivorySqlPackageMode(db, cancel))
        fail("IvorySQL 包管理需要 UTF8、Oracle 模式和默认标识符大小写互换设置");
    if (p.driver == K::MogDb && !mogDbPackageMode(db, cancel))
        fail("MogDB 包管理需要 Oracle 兼容模式数据库");
    if (p.driver == K::XuguDb || p.driver == K::GBase8s || p.driver == K::MogDb)
        verifyPackageDatabase(db, p.driver, n, cancel);
    SourceDefinition d;
    d.node = n;
    const auto highGo = p.driver == K::HighGo ? highGoPackageCatalog(db, cancel) : std::nullopt;
    if (p.driver == K::HighGo && !highGo)
        fail("当前瀚高数据库未提供程序包目录");
    const auto r = read(db, highGo ? highGoPackageDefinitionSql(*highGo, n) : packageDefinitionSql(p, n), cancel);
    if (r.rows.isEmpty())
        fail("包头 / 包体不存在，或当前账号无权读取完整定义");
    const bool body = n.kind == "packageBody";
    if (transwarp(p.driver)) {
        if (r.rows.size() != 1)
            fail("包目录不唯一，请重新读取");
        const auto text =
            value(r, r.rows[0], body ? "package_body" : "full_text");
        if (text.trimmed().isEmpty())
            fail("包头 / 包体不存在或完整源码不可见");
        const auto canonicalName = value(r, r.rows[0], "package_name"),
                   canonicalScope = value(r, r.rows[0], "database_name");
        if (!canonicalName.isEmpty())
            d.node.object = canonicalName;
        if (!canonicalScope.isEmpty())
            d.node.schema = d.node.database = canonicalScope;
        d.sql = normalized(text, p, d.node);
        for (const auto &key : {"owner_name", "owner_type", "create_time"})
            d.creationContext[QString("transwarp_") + key] =
                value(r, r.rows[0], key);
        if (d.creationContext["transwarp_owner_name"].toString().isEmpty())
            fail("包拥有者信息不可读，请重新读取");
    } else if (highGo) {
        const auto row = r.rows.value(0);
        if (r.rows.size() != 1 || row.value(0).toString().trimmed().isEmpty())
            fail("包头 / 包体不存在或完整源码不可见");
        const auto source = row[0].toString().trimmed();
        d.node.tableProperties["highGoBarePackageSchema"] = row.value(body ? 1 : 5);
        d.node.tableProperties["highGoBarePackageName"] = row.value(body ? 2 : 6);
        d.sql = sourceText(source, p, d.node);
        auto parsed = header(d.sql, p.driver);
        auto bytes = parsed.bytes;
        if (!parsed.wrapped && tokenText(parsed, parsed.tokens.size() - 1) != ";")
            bytes.insert(parsed.tokens.last().end, ";");
        if (!body) {
            // Catalog source usually contains only the declarations and END.
            // A stored CREATE statement already includes its creation clauses.
            if (d.sql.startsWith("CREATE OR REPLACE PACKAGE " + qualified(p, d.node) + " AS\n")) {
                auto attributes = QString(truth(row.value(2).toString()) ? " AUTHID DEFINER" : " AUTHID CURRENT_USER");
                if (truth(row.value(4).toString())) attributes += " DEFAULT COLLATION USING_NLS_COMP";
                bytes.insert(parsed.nameEnd, attributes.toUtf8());
                bytes.insert(parsed.verbEnd, truth(row.value(1).toString()) ? " EDITIONABLE" : " NONEDITIONABLE");
            }
            if (!row.value(3).toString().isEmpty()) {
                d.creationContext["readOnlyDefinition"] = true;
                d.creationContext["readOnlyReason"] = "该包带有访问白名单，请通过原始 DDL 编辑。";
            }
        }
        d.sql = QString::fromUtf8(bytes);
    } else if (p.driver == K::IvorySql) {
        ivoryPackageSource(r, p, d);
    } else if (p.driver == K::OpenTenBase) {
        openTenBasePackageSource(r, p, d);
    } else if (p.driver == K::Oscar) {
        int line = 1;
        QString source;
        for (const auto &row : r.rows) {
            if (row.value(0).toInt() != line++ || row.value(1).isNull())
                fail("神通包源码行不完整，请刷新后重试");
            // Physical source lines retain their newline in this catalog.
            // Never insert a separator into a possible storage fragment.
            source += row.value(1).toString();
        }
        d.sql = sourceText(source, p, n);
        oscarPackageContext(db, p, d, cancel);
    } else if (p.driver == K::PolarDbPostgres || p.driver == K::GoldenDb) {
        int line = 1;
        QString owner;
        for (const auto &row : r.rows) {
            const auto sourceOwner = row.value(2).toString();
            if (row.value(0).toInt() != line++ || row.value(1).isNull() ||
                sourceOwner.isEmpty() ||
                (!owner.isEmpty() && owner != sourceOwner))
                fail("包源码行或拥有者信息不完整，请重新读取");
            owner = sourceOwner;
            auto text = row.value(1).toString();
            d.sql += text;
            if (line <= r.rows.size() && !text.endsWith('\n'))
                d.sql += '\n';
        }
        d.creationContext["packageSourceOwner"] = owner;
        d.sql = sourceText(d.sql, p, n);
    } else if (oracle(p.driver)) {
        if ((p.driver == K::YashanDb || p.driver == K::Db2) &&
            r.rows.size() != 1)
            fail("包源码目录不唯一，请刷新后重试");
        for (const auto &row : r.rows)
            d.sql += row.value(0).toString();
        d.sql = sourceText(d.sql, p, n);
        if (p.driver == K::Db2)
            db2PackageContext(db, p, d, cancel);
    } else if (p.driver == K::GBase8s) {
        int sequence = 1;
        QString procid;
        for (const auto &row : r.rows) {
            if (row.value(0).toInt() != sequence++ || row.value(1).isNull() ||
                row.value(2).toString().isEmpty() ||
                (!procid.isEmpty() && procid != row.value(2).toString()))
                fail("包源码片段不完整或不唯一，请刷新后重试");
            procid = row.value(2).toString();
            auto chunk = row.value(1).toString();
            // Storage pads every fragment with NULs, including intermediate
            // fragments ending at a multibyte-character boundary. Spaces and
            // newlines before the padding belong to the original source.
            const auto padding = chunk.indexOf(QChar(0));
            if (padding >= 0) {
                for (int i = padding; i < chunk.size(); ++i)
                    if (!chunk[i].isNull())
                        fail("服务器返回了未知的包源码片段格式");
                chunk.truncate(padding);
            }
            d.sql += chunk;
        }
        if (!n.key.isEmpty() && n.key!=procid) fail("GBase 8s 包源码身份已变化，请刷新目录。");
        d.node.key=procid;
        d.creationContext["gbase8sPackageProcid"]=procid;
        d.sql = sourceText(d.sql, p, n);
    } else if (p.driver == K::MariaDB) {
        if (r.rows.size() != 1)
            fail("未能唯一定位程序包");
        d.sql = value(r, r.rows[0],
                      body ? "Create Package Body" : "Create Package");
        d.sqlMode = value(r, r.rows[0], "sql_mode");
        d.creationContext["charset"] =
            value(r, r.rows[0], "character_set_client");
        d.creationContext["collation"] =
            value(r, r.rows[0], "collation_connection");
        d.creationContext["databaseCollation"] =
            value(r, r.rows[0], "Database Collation");
    } else if (p.driver == K::Firebird) {
        const auto text = value(r, r.rows[0],
                                body ? "RDB$PACKAGE_BODY_SOURCE"
                                     : "RDB$PACKAGE_HEADER_SOURCE");
        if (text.trimmed().isEmpty())
            fail("包定义不可见或不存在");
        QString security;
        if (!body) {
            const auto fields =
                read(db,
                     "SELECT RDB$FIELD_NAME FROM RDB$RELATION_FIELDS WHERE "
                     "RDB$RELATION_NAME='RDB$PACKAGES' AND "
                     "RDB$FIELD_NAME='RDB$SQL_SECURITY'",
                     cancel, {1, 8192, 4096});
            if (!fields.rows.isEmpty() &&
                fields.rows[0].value(0).toString().trimmed() ==
                    "RDB$SQL_SECURITY") {
                const auto mode = read(db,
                                       "SELECT RDB$SQL_SECURITY FROM "
                                       "RDB$PACKAGES WHERE RDB$PACKAGE_NAME=" +
                                           lit(n.object, p.driver),
                                       cancel, {1, 8192, 4096});
                if (mode.rows.size() != 1)
                    fail("包头在读取过程中发生变化，请刷新后重试");
                if (!mode.rows[0].value(0).isNull()) {
                    const auto flag =
                        mode.rows[0].value(0).toString().toLower();
                    security = (flag == "1" || flag == "true" || flag == "t")
                                   ? " SQL SECURITY DEFINER"
                                   : " SQL SECURITY INVOKER";
                }
            }
        }
        d.sql = "CREATE " + packageKeyword(n.kind) + " " + qualified(p, n) +
                security + "\n" +
                (text.trimmed().startsWith("AS", Qt::CaseInsensitive)
                     ? QString{}
                     : QString("AS\n")) +
                text;
        d.creationContext["validBody"] =
            value(r, r.rows[0], "RDB$VALID_BODY_FLAG");
    } else if (p.driver == K::XuguDb) {
        if (r.rows.size() != 1)
            fail("未能唯一定位程序包");
        d.sql = sourceText(value(r, r.rows[0], body ? "BODY" : "SPEC"), p, n);
        d.creationContext["valid"] = truth(value(r, r.rows[0], "VALID"));
        d.creationContext["allOk"] = truth(value(r, r.rows[0], "ALL_OK"));
        d.creationContext["created"] = value(r, r.rows[0], "CREATE_TIME");
        d.creationContext["comments"] = value(r, r.rows[0], "COMMENTS");
    } else {
        if (r.rows.size() != 1)
            fail("程序包目录不唯一，请刷新后重试");
        auto source = r;
        if (p.driver == K::Vastbase) {
            // dbe_pldeveloper.gs_source also retains failed CREATE attempts.
            // Resolve the live catalog's original statement by package OID.
            const auto oid = value(r, r.rows[0], "oid");
            if (!QRegularExpression("^[0-9]+$").match(oid).hasMatch())
                fail("无法确认包目录 OID，请刷新后重试");
            QueryResult original;
            const auto table = read(
                db,
                "SELECT c.oid FROM pg_catalog.pg_class c JOIN "
                "pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE "
                "n.nspname='pg_catalog' AND c.relname='pg_vastbase_source'",
                cancel, {1, 8192, 1024});
            if (!table.rows.isEmpty())
                original = read(db,
                                "SELECT source FROM "
                                "pg_catalog.pg_vastbase_source WHERE id=" +
                                    oid,
                                cancel, {4, 8 * 1024 * 1024, 1024 * 1024});
            QString full;
            for (const auto &row : original.rows) {
                const auto text = row.value(0).toString();
                if (!sql::isPackageDefinition(text.toStdString(),
                                              sql::Dialect::Oracle))
                    continue;
                const auto h = header(text, p.driver);
                if (h.name != n.object ||
                    (!h.schema.isEmpty() && h.schema != n.schema) ||
                    h.body != body)
                    continue;
                if (!full.isEmpty())
                    fail("包目录原始源码不唯一，已取消读取");
                full = text;
            }
            if (!full.isEmpty()) {
                const auto target =
                    column(source, body ? "pkgbodydeclsrc" : "pkgspecsrc");
                if (target < 0)
                    fail("包目录缺少源码字段");
                source.rows[0][target] = full;
                if (body) {
                    const auto init = column(source, "pkgbodyinitsrc");
                    if (init >= 0)
                        source.rows[0][init] = QString{};
                }
            } else if (!body) {
                const auto config = value(r, r.rows[0], "pkgconfig").trimmed();
                if (!config.isEmpty() && config != "{}")
                    fail("此包带有独立运行设置，但完整创建语句不可读；已停止生"
                         "成可能丢失设置的定义");
            }
        }
        d.sql = postgresPackageSource(source, p, n);
        if (p.driver == K::MogDb) {
            for (const auto *field : {"oid", "pkgowner", "pkgsecdef", "pkgacl"})
                d.creationContext[field] = value(r, r.rows[0], field);
            d.creationContext["packageSecurityDefiner"] =
                truth(value(r, r.rows[0], "pkgsecdef"));
        }
        if (p.driver == K::UxDb)
            uxPackageContext(db, r, p, d, cancel);
    }
    if (d.sql.trimmed().isEmpty())
        fail("服务器未返回完整的包定义");
    if (d.sql.toUtf8().size() > 4 * 1024 * 1024)
        fail("包定义超过 4 MB 完整读取上限");
    if (usesOracleSql(p.driver))
        d.creationContext["wrapped"] = header(d.sql, p.driver).wrapped;
    d.exists = true;
    return d;
}
QString packageScript(Database &db, const ConnectionProfile &p,
                      const CatalogNode &n, const Cancellation &cancel) {
    const auto first = readPackageDefinition(db, p, n, cancel);
    QVector<SourceDefinition> definitions{first};
    if (n.kind == "package") {
        const auto children = loadPackageCatalog(db, p, n, cancel);
        const auto body = std::find_if(
            children.nodes.cbegin(), children.nodes.cend(),
            [](const auto &child) { return child.kind == "packageBody"; });
        if (body != children.nodes.cend())
            definitions << readPackageDefinition(db, p, *body, cancel);
    }
    for (auto &d : definitions) {
        d.sql = normalized(rewritePackageTarget(d.sql, p, d.node), p, d.node);
        auto h = header(d.sql, p.driver);
        if (h.wrapped)
            continue;
        if (h.tokens.isEmpty())
            fail("包源码不完整");
        const auto last = h.tokens.last();
        const bool semicolon = tokenText(h, h.tokens.size() - 1) == ";";
        if (p.driver == K::Firebird && semicolon)
            h.bytes.remove(last.begin, last.end - last.begin);
        else if (p.driver != K::Firebird && !semicolon)
            h.bytes.insert(last.end, ";");
        d.sql = QString::fromUtf8(h.bytes).trimmed();
    }
    QStringList sql;
    if (p.driver == K::HighGo)
        sql << "-- 瀚高程序包需要在 Oracle 兼容模式下执行。";
    if (p.driver == K::GBase8s)
        sql << "-- 所属用户：" + n.schema.simplified() +
                   "；请使用此用户执行包 DDL（不支持 Schema 前缀）。"
            << "-- JDBC 连接需启用 DELIMIDENT=y；执行后当前会话使用 Oracle SQL "
               "模式。"
            << "SET ENVIRONMENT SQLMODE 'ORACLE';";
    if (p.driver == K::MariaDB) {
        QString delimiter;
        for (const auto *candidate : {"$$", "//", "%%", "//QUESAIL//"}) {
            if (std::none_of(
                    definitions.cbegin(), definitions.cend(),
                    [&](const auto &d) { return d.sql.contains(candidate); })) {
                delimiter = candidate;
                break;
            }
        }
        if (delimiter.isEmpty())
            fail("无法为包定义选择脚本结束符");
        sql << "SET @quesail_package_sql_mode = @@SESSION.sql_mode;"
            << "SET @quesail_package_collation = "
               "@@SESSION.collation_connection;"
            << "DELIMITER " + delimiter;
        for (const auto &d : definitions) {
            sql << "SET SESSION sql_mode=" + lit(d.sqlMode, p.driver) +
                       delimiter;
            const auto collation = d.creationContext["collation"].toString();
            if (!collation.isEmpty())
                sql << "SET SESSION collation_connection=" +
                           lit(collation, p.driver) + delimiter;
            sql << d.sql + '\n' + delimiter;
        }
        sql << "SET SESSION collation_connection=@quesail_package_collation" +
                   delimiter;
        sql << "SET SESSION sql_mode=@quesail_package_sql_mode" + delimiter
            << "DELIMITER ;";
    } else if (transwarp(p.driver)) {
        sql << "!set plsqlUseSlash true" << "SET plsql.use.slash=true;"
            << "USE " + quoteIdentifier(scope(p, n), K::MariaDB) + ";";
        for (const auto &d : definitions)
            sql << d.sql << "/";
        sql << "SET plsql.use.slash=false;" << "!set plsqlUseSlash false";
    } else if (p.driver == K::GoldenDb) {
        QString delimiter;
        for (const auto *candidate : {"$$", "//", "%%", "//QUESAIL//"})
            if (std::none_of(
                    definitions.cbegin(), definitions.cend(),
                    [&](const auto &d) { return d.sql.contains(candidate); })) {
                delimiter = candidate;
                break;
            }
        if (delimiter.isEmpty())
            fail("无法为包定义选择脚本结束符");
        sql << "-- 请在提供 ALL_SOURCE 的 GoldenDB Oracle 兼容租户中执行。"
            << "DELIMITER " + delimiter;
        for (const auto &d : definitions)
            sql << d.sql + '\n' + delimiter;
        sql << "DELIMITER ;";
    } else if (p.driver == K::Firebird) {
        QString delimiter;
        for (const auto *candidate : {"^", "!!", "~NDG~"})
            if (std::none_of(
                    definitions.cbegin(), definitions.cend(),
                    [&](const auto &d) { return d.sql.contains(candidate); })) {
                delimiter = candidate;
                break;
            }
        if (delimiter.isEmpty())
            fail("无法为包定义选择脚本结束符");
        sql << "SET TERM " + delimiter + " ;";
        for (const auto &d : definitions) {
            sql << d.sql + '\n' + delimiter;
        }
        sql << "SET TERM ; " + delimiter;
    } else {
        if (p.driver == K::Db2)
            sql << "-- 以下 SET 语句恢复包的编译 Schema / "
                   "PATH，并保留在执行会话中。";
        for (const auto &d : definitions) {
            if (p.driver == K::Db2) {
                if (d.creationContext["readOnlyDefinition"].toBool())
                    fail(d.creationContext["readOnlyReason"].toString());
                const auto schema =
                    d.creationContext["db2Qualifier"].toString();
                const auto path = d.creationContext["db2Path"].toString();
                if (!schema.isEmpty())
                    sql << "SET CURRENT SCHEMA = " + lit(schema, p.driver) +
                               ";";
                if (!path.isEmpty())
                    sql << "SET CURRENT PATH = " + path + ";";
            }
            sql << d.sql << "/";
        }
    }
    return sql.join('\n') + '\n';
}

void validateStoredPgPackage(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                            const Cancellation& cancel) {
    if ((profile.driver!=K::IvorySql && profile.driver!=K::OpenGauss && profile.driver!=K::GaussDb && profile.driver!=K::UxDb && profile.driver!=K::GBase8c) ||
        profile.readOnly || profile.http.enabled)
        fail("验证程序包需要可写的直连或 SSH 会话。");
    identity(profile,node);
    verifyPackageWriteScope(db,profile,node,cancel);
    if (profile.driver!=K::UxDb) {
        const auto database=read(db,"SELECT pg_catalog.current_database()",cancel,{1,8192,2048});
        if (database.rows.size()!=1 || (!node.database.isEmpty() && database.rows.front().value(0).toString()!=node.database))
            fail("程序包所在数据库已变化，请刷新目录。");
    }
    if (profile.driver==K::OpenGauss || profile.driver==K::GaussDb) {
        const auto options=read(db,"SHOW behavior_compat_options",cancel,{1,8192,2048});
        auto flags=options.rows.value(0).value(0).toString().split(',');
        for (auto& flag:flags) flag=flag.trimmed();
        if (flags.contains("plpgsql_dependency")) {
            readPackageDefinition(db,profile,node,cancel);
            execute(db,packageCompileSql(profile,node),cancel);
            return;
        }
        if (profile.driver==K::GaussDb)
            fail("GaussDB 独立编译程序包需要当前会话启用 plpgsql_dependency。也可保存包定义以重新编译。");
    }
    transactionAction(db,TransactionAction::Begin,cancel);
    try {
        if (usesGaussCatalog(profile.driver))
            execute(db,"SET LOCAL lockwait_timeout = 5000",cancel);
        else execute(db,"SET LOCAL lock_timeout = '5s'",cancel);
        execute(db,"SET LOCAL check_function_bodies = on",cancel);
        QVector<SourceDefinition> definitions;
        definitions << readPackageDefinition(db,profile,node,cancel);
        if (node.kind=="package") {
            const auto parts=loadPackageCatalog(db,profile,node,cancel);
            if (parts.cancelled || !parts.error.isEmpty())
                fail(parts.error.isEmpty() ? QString("验证已停止。") : parts.error);
            for (const auto& part:parts.nodes)
                if (part.kind=="packageBody") definitions << readPackageDefinition(db,profile,part,cancel);
        }
        for (const auto& definition:definitions) {
            if (definition.creationContext.value("readOnlyDefinition").toBool())
                fail("当前账号只能查看此程序包。");
            execute(db,preparePackageSql(definition.sql,profile,definition.node,true),cancel);
        }
        transactionAction(db,TransactionAction::Rollback,cancellation());
    } catch (...) {
        try { transactionAction(db,TransactionAction::Rollback,cancellation()); } catch (...) {}
        throw;
    }
}

void recompileFirebirdPackage(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                              const Cancellation& cancel) {
    if (profile.driver!=K::Firebird || profile.readOnly || profile.http.enabled || isSystemCatalogNode(profile.driver,node))
        fail("请选择可写连接中的 Firebird 用户包。");
    identity(profile,node);
    transactionAction(db,TransactionAction::Begin,cancel);
    bool commitAttempted=false;
    try {
        auto selected=node;
        if (selected.kind=="package") selected.kind="packageSpec";
        QVector<SourceDefinition> definitions{readPackageDefinition(db,profile,selected,cancel)};
        const bool preserveValidBody=definitions.front().creationContext.value("validBody").toVariant().toInt()==1;
        if (node.kind=="package") {
            const auto children=loadPackageCatalog(db,profile,node,cancel);
            if (!children.error.isEmpty() || children.cancelled || children.truncated)
                fail("未完整读取 Firebird 包的组成。");
            for (const auto& part:children.nodes)
                if (part.kind=="packageBody")
                    definitions << readPackageDefinition(db,profile,part,cancel);
        } else if (node.kind=="packageSpec" && preserveValidBody) {
            // Firebird invalidates the compiled body even when ALTER PACKAGE reuses the same header.
            auto body=node;
            body.kind="packageBody";
            definitions << readPackageDefinition(db,profile,body,cancel);
        }
        for (const auto& definition:definitions) {
            if (!definition.exists || definition.creationContext.value("readOnlyDefinition").toBool())
                fail("当前 Firebird 定义不可重新编译。");
            execute(db,preparePackageSql(definition.sql,profile,definition.node,true),cancel);
        }
        const bool compiledBody=definitions.back().node.kind=="packageBody";
        if (compiledBody || preserveValidBody) {
            const auto validity=read(db,"SELECT RDB$VALID_BODY_FLAG FROM RDB$PACKAGES WHERE RDB$PACKAGE_NAME="+
                lit(node.object,K::Firebird),cancel,{2,8192,2048});
            if (validity.rows.size()!=1 || validity.rows.front().value(0).toInt()!=1)
                fail("Firebird 包体无有效的编译结果，本次修改已回滚。");
        }
        commitAttempted=true;
        transactionAction(db,TransactionAction::Commit,cancel);
    } catch (...) {
        if (!commitAttempted || (db.healthy() && db.transactionState()==TransactionState::Active))
            try { transactionAction(db,TransactionAction::Rollback,cancellation()); } catch (...) {}
        throw;
    }
}

SourceDesignResult applyPackageChanges(Database &db, const ConnectionProfile &p,
                                       const SourceDefinition &before,
                                       const CatalogNode &n,
                                       const QString &source, bool remove,
                                       const Cancellation &cancel) {
    SourceDesignResult out;
    out.definition = before;
    bool attempted = false, transaction = false, commitAttempted = false;
    try {
        identity(p, n);
        if (p.readOnly || p.http.enabled)
            fail("保存程序包需要可写的直连或 SSH 连接");
        verifyPackageWriteScope(db, p, n, cancel);
        if (transwarp(p.driver)) {
            execute(db, "USE " + quoteIdentifier(scope(p, n), K::MariaDB),
                    cancel);
            execute(db, "SET plsql.use.slash=true", cancel);
        }
        if (remove && !before.exists)
            fail("包尚未创建");
        if (p.driver==K::PolarDbPostgres && remove && n.kind=="packageBody")
            requirePolarPackageVersion(db,cancel,"2.0.14.17.34.0","单独删除包体");
        if (before.exists &&
            (before.node.object != n.object || before.node.schema != n.schema ||
             before.node.database != n.database ||
             (before.node.kind == "packageBody") != (n.kind == "packageBody")))
            fail("已有包的名称或类型不能更改，请新建对象");
        auto statement =
            remove ? packageDropSql(p, n)
                   : preparePackageSql(source, p, n, before.exists);
        if (p.driver == K::Firebird || p.driver == K::Db2 ||
            p.driver == K::PolarDbPostgres || p.driver == K::IvorySql ||
            (postgresPackages(p.driver) && p.driver != K::MogDb)) {
            transactionAction(db, TransactionAction::Begin, cancel);
            transaction = true;
        }
        if (before.exists) {
            const auto fresh =
                readPackageDefinition(db, p, before.node, cancel);
            if (fresh.sql != before.sql || fresh.sqlMode != before.sqlMode ||
                ((p.driver == K::MariaDB || p.driver == K::UxDb ||
                  p.driver == K::Oscar || p.driver == K::Db2 ||
                  p.driver == K::GoldenDb || p.driver == K::PolarDbPostgres ||
                  transwarp(p.driver) || p.driver == K::OpenTenBase ||
                  p.driver == K::IvorySql || p.driver == K::MogDb) &&
                 fresh.creationContext != before.creationContext))
                fail("包已被其他会话修改，请重新读取后核对");
            if (fresh.creationContext["readOnlyDefinition"].toBool())
                fail(
                    fresh.creationContext["readOnlyReason"].toString().isEmpty()
                        ? QString("系统程序包仅支持查看定义")
                        : fresh.creationContext["readOnlyReason"].toString());
        }
        if (before.exists && !remove && n.kind != "packageBody") {
            auto root = n;
            root.kind = "package";
            const auto children = loadPackageCatalog(db, p, root, cancel);
            const auto body = std::find_if(
                children.nodes.cbegin(), children.nodes.cend(),
                [](const auto &part) { return part.kind == "packageBody"; });
            if (body != children.nodes.cend()) {
                auto snapshot = readPackageDefinition(db, p, *body, cancel);
                snapshot.exists = false;
                snapshot.creationContext["packageRecovery"] = true;
                out.dependentDrafts << snapshot;
            }
        }
        if (p.driver == K::MariaDB) {
            auto mode = before.sqlMode;
            auto collation = before.creationContext["collation"].toString();
            if (!before.exists && !before.creationContext["packageRecovery"].toBool()) {
                if (n.kind == "packageBody") {
                    const auto specification = readPackageDefinition(db, p, part(n, false), cancel);
                    mode = specification.sqlMode;
                    collation = specification.creationContext["collation"].toString();
                } else {
                    mode = read(db, "SELECT @@sql_mode", cancel, {1, 8192, 8192})
                               .rows.value(0).value(0).toString();
                }
                const bool oracleSyntax = mariaPackageUsesOracleSyntax(header(statement, p.driver));
                if (oracleSyntax && !mariaOracleSqlMode(mode))
                    mode += (mode.isEmpty() ? QString{} : QString(",")) + "ORACLE";
                else if (!oracleSyntax) {
                    const auto version = mariaDbVersionNumbers(db.serverVersion());
                    if (!version || *version < std::pair{11, 4})
                        fail("SQL/PSM 程序包需要 MariaDB 11.4 或以上版本");
                    auto modes = mode.split(',', Qt::SkipEmptyParts);
                    modes.erase(std::remove_if(modes.begin(),modes.end(),[](const auto &flag) {
                        return flag.compare("ORACLE", Qt::CaseInsensitive) == 0;
                    }),modes.end());
                    mode = modes.join(',');
                }
            }
            execute(db, "SET SESSION sql_mode=" + lit(mode, p.driver), cancel);
            if (!collation.isEmpty())
                execute(db, "SET SESSION collation_connection=" + lit(collation, p.driver),
                        cancel);
        }
        if (p.driver == K::Db2 &&
            (before.exists ||
             before.creationContext["packageRecovery"].toBool())) {
            const auto schema =
                before.creationContext["db2Qualifier"].toString();
            const auto path = before.creationContext["db2Path"].toString();
            if (!schema.isEmpty())
                execute(db, "SET CURRENT SCHEMA = " + lit(schema, p.driver),
                        cancel);
            if (!path.isEmpty())
                execute(db, "SET CURRENT PATH = " + path, cancel);
        }
        if (p.driver == K::GBase8s)
            execute(db, "SET ENVIRONMENT SQLMODE 'ORACLE'", cancel);
        const bool tenBaseBodyDrop=p.driver==K::OpenTenBase && remove && n.kind=="packageBody";
        const bool guardedBodyDrop=(p.driver==K::PolarDbPostgres || tenBaseBodyDrop) && remove && n.kind=="packageBody";
        const auto specification=guardedBodyDrop ? readPackageDefinition(db,p,part(n,false),cancel) : SourceDefinition{};
        const auto readAcl=[&] {
            const auto sql="SELECT p.pkgacl::text FROM pg_catalog.pg_package p JOIN pg_catalog.pg_namespace n "
                "ON n.oid=p.pkgnamespace WHERE n.nspname="+lit(n.schema,p.driver)+" AND p.pkgname="+lit(n.object,p.driver);
            const auto result=read(db,sql,cancel,{2,65536,32768});
            if (result.rows.size()!=1 || result.truncated || result.cellTruncated)
                fail("无法核对 OpenTenBase 包授权。");
            return result.rows.front().value(0);
        };
        QVariant beforeAcl;
        if (tenBaseBodyDrop) {
            // DROP PACKAGE BODY in OpenTenBase 5.21 passes an invalid collation name to its catalog writer.
            // Replacing the specification clears the implementation while preserving the package row.
            beforeAcl=readAcl();
            statement=preparePackageSql(specification.sql,p,specification.node,true);
        }
        attempted = true;
        execute(db, statement, cancel);
        if (guardedBodyDrop) {
            const auto current=readPackageDefinition(db,p,specification.node,cancel);
            if (!current.exists || current.sql!=specification.sql ||
                current.creationContext!=specification.creationContext ||
                (tenBaseBodyDrop && readAcl()!=beforeAcl))
                fail("服务器修改了包规范，已取消删除包体。");
            auto root=n;
            root.kind="package";
            const auto children=loadPackageCatalog(db,p,root,cancel);
            if (children.cancelled || children.truncated || !children.error.isEmpty() ||
                std::any_of(children.nodes.cbegin(),children.nodes.cend(),[](const auto& child) {
                    return child.kind=="packageBody";
                })) fail("未能确认包体已删除，已取消本次变更。");
        }
        if (!out.dependentDrafts.isEmpty()) {
            auto root = n;
            root.kind = "package";
            const auto after = loadPackageCatalog(db, p, root, cancel);
            if (std::any_of(after.nodes.cbegin(), after.nodes.cend(),
                            [](const auto &part) {
                                return part.kind == "packageBody";
                            }))
                out.dependentDrafts.clear();
        }
        if (transaction) {
            commitAttempted = true;
            transactionAction(db, TransactionAction::Commit, cancel);
            transaction = false;
        }
        out.applied = true;
        out.deleted = remove;
        out.definition.node = n;
        out.definition.exists = !remove;
        if (!remove) {
            try {
                auto refreshed=n;
                if (p.driver==K::GBase8s) refreshed.key.clear();
                out.definition = readPackageDefinition(db,p,refreshed,cancel);
            } catch (const std::exception &e) {
                out.refreshError = QString::fromUtf8(e.what());
                out.definition.sql = statement;
            }
            if (out.refreshError.isEmpty() && oracle(p.driver) &&
                p.driver != K::Dameng && p.driver != K::HighGo &&
                p.driver != K::SunDb && p.driver != K::YashanDb &&
                p.driver != K::Oscar && p.driver != K::Db2 &&
                p.driver != K::PolarDbPostgres && p.driver != K::GoldenDb) {
                try {
                    const auto errors =
                        read(db,
                             "SELECT line,position,text FROM all_errors WHERE "
                             "owner=" +
                                 lit(n.schema, p.driver) + " AND name=" +
                                 lit(n.object, p.driver) + " AND type=" +
                                 lit(packageKeyword(n.kind), p.driver) +
                                 " ORDER BY sequence",
                             cancel);
                    for (const auto &row : errors.rows)
                        out.warning += QString("%1:%2 %3\n")
                                           .arg(row.value(0).toString(),
                                                row.value(1).toString(),
                                                row.value(2).toString());
                } catch (const std::exception &e) {
                    out.warning = "定义已保存，编译诊断暂不可读：" +
                                  QString::fromUtf8(e.what());
                }
            }
            if (p.driver == K::Oscar) {
                try {
                    execute(db, packageCompileSql(p, n), cancel);
                } catch (const std::exception &e) {
                    out.warning = "定义已保存，编译未完成：" +
                                  QString::fromUtf8(e.what());
                }
            }
            if (n.kind != "packageBody")
                out.warning +=
                    (out.warning.isEmpty() ? QString{} : QString("\n")) +
                    "包头已保存；若包体依赖的声明发生变化，请检查并保存 / "
                    "编译包体。";
            if (!out.dependentDrafts.isEmpty())
                out.warning += "\n" + databaseKindName(p.driver) +
                               " "
                               "替换包头时已删除原包体。完整源码已保留为包体草"
                               "稿，请核对声明后重新保存包体。";
            if (p.driver == K::XuguDb && out.refreshError.isEmpty() &&
                (!out.definition.creationContext["valid"].toBool() ||
                 !out.definition.creationContext["allOk"].toBool()))
                out.warning +=
                    "\n服务器报告包或包内成员无效，请修正定义后重新编译。";
        }
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.cancelled = cancel->load();
        if (p.driver == K::Firebird &&
            out.error.contains("in use", Qt::CaseInsensitive))
            out.error += "\n其他连接仍在使用此包。请结束相关调用并断开使用该包"
                         "的连接，再重试保存。";
        if (transaction) {
            try {
                transactionAction(db, TransactionAction::Rollback,
                                  cancellation());
                out.rolledBack = !commitAttempted;
                out.partial = commitAttempted && attempted;
            } catch (...) {
                out.partial = attempted;
            }
        } else
            out.partial = attempted;
    }
    return out;
}
SourceDesignResult applyPackageChanges(const ConnectionProfile &p,
                                       const SourceDefinition &before,
                                       const CatalogNode &n, const QString &sql,
                                       bool remove,
                                       const Cancellation &cancel) {
    try {
        if (p.readOnly || p.http.enabled)
            fail("保存程序包需要可写的直连或 SSH 连接");
        identity(p, n);
        if (!remove)
            preparePackageSql(sql, p, n, before.exists);
        auto connection = p;
        if ((p.driver==K::GoldenDb || p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::OpenGauss) && !n.database.isEmpty())
            connection.database = n.database;
        if (p.driver==K::PolarDbPostgres || p.driver==K::OpenGauss) connection.advanced.initialSql.clear();
        if (p.driver == K::MariaDB &&
            (before.exists ||
             before.creationContext["packageRecovery"].toBool()) &&
            !before.creationContext["charset"].toString().isEmpty())
            connection.advanced.charset =
                before.creationContext["charset"].toString();
        if (p.driver==K::GBase8s) connection=informixObjectProfile(connection,n,InformixSqlMode::Oracle);
        auto db = connectDatabase(connection);
        return applyPackageChanges(*db,(p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::OpenGauss) ? connection : p,before,n,sql,remove,cancel);
    } catch (const std::exception &e) {
        SourceDesignResult r;
        r.definition = before;
        r.error = QString::fromUtf8(e.what());
        r.cancelled = cancel->load();
        return r;
    }
}
} // namespace quesail
