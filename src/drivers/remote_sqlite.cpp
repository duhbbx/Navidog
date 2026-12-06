#include "navidog/remote_sqlite.hpp"
#include "collector.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace navidog {
using native::fail;

bool isSqliteHttpInfoCommand(const QString& text) {
    if (!text.trimmed().startsWith('{')) return false;
    const auto object = QJsonDocument::fromJson(text.toUtf8()).object();
    return object.size() == 1 && object.value("operation").toString() == "info";
}

bool validateSqliteHttpStatement(const QString& sqlText, qsizetype parameterCount, bool readOnly, bool definition) {
    const auto sql = sqlText.toUtf8();
    if (sql.isEmpty() || sql.size() > 1024*1024 || parameterCount > 999)
        fail("HTTP SQLite 请求超出了单条语句或参数上限。");
    native::validate(sqlText, sql::Dialect::SQLite, definition);
    const auto scanned = sql::lex(sql.toStdString(), sql::Dialect::SQLite);
    QByteArray statement;
    int depth = 0;
    QList<QByteArray> tokens;
    for (const auto& token : scanned.tokens) {
        if (token.kind == sql::TokenKind::Comment) continue;
        const auto word = sql.mid(token.begin, token.end-token.begin).toUpper();
        tokens << word;
        if (word == "(") ++depth;
        if (word == ")") --depth;
        if (depth != 0 || token.kind != sql::TokenKind::Word) continue;
        if (statement.isEmpty()) {
            statement = word;
            if (statement != "WITH" && statement != "PRAGMA") break;
        } else if (word == "SELECT" || word == "INSERT" || word == "UPDATE" ||
                   word == "DELETE" || word == "REPLACE" || word == "VALUES") {
            statement = word;
            break;
        }
    }
    static const QSet<QByteArray> unsupported{"BEGIN","END","SAVEPOINT","RELEASE","COMMIT","ROLLBACK",
        "ATTACH","DETACH","VACUUM"};
    if (unsupported.contains(statement))
        fail("当前 HTTP SQLite 连接以单个请求完成操作，不支持该会话语句。");
    if (statement == "PRAGMA") {
        const auto nameIndex = tokens.value(2)=="." ? 3 : 1;
        const auto name = tokens.value(nameIndex);
        const auto arguments = tokens.value(nameIndex+1);
        static const QSet<QByteArray> readers{"TABLE_INFO","TABLE_XINFO","TABLE_LIST","INDEX_INFO","INDEX_XINFO",
            "INDEX_LIST","FOREIGN_KEY_LIST","FOREIGN_KEY_CHECK","INTEGRITY_CHECK","QUICK_CHECK"};
        static const QSet<QByteArray> settings{"SCHEMA_VERSION","USER_VERSION","COMPILE_OPTIONS","FUNCTION_LIST",
            "DATABASE_LIST","COLLATION_LIST"};
        if (arguments=="=" || (!readers.contains(name) &&
            !(settings.contains(name) && (arguments.isEmpty() || arguments==";"))))
            fail("当前 HTTP SQLite 连接仅支持读取已知的 PRAGMA 目录信息。");
    }
    const bool read = statement == "SELECT" || statement == "VALUES" || statement == "EXPLAIN" || statement == "PRAGMA";
    if (readOnly && !read) fail("只读连接只允许查询。");
    return read;
}
}
