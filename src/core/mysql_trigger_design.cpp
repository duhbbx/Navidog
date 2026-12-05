#include "navidog/mysql_trigger_design.hpp"
#include "navidog/sql.hpp"
#include <QJsonArray>
#include <stdexcept>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString &message) { throw std::runtime_error(message.toStdString()); }
QString literal(const QString &value) {
    return "CONVERT(X'" + QString::fromLatin1(value.toUtf8().toHex()) + "' USING utf8mb4)";
}
QueryResult read(Database &db, const QString &sql, const Cancellation &cancel) {
    if (cancel->load()) fail("操作已停止");
    auto result = db.executeDefinition(sql, {1000, 4 * 1024 * 1024, 1024 * 1024}, cancel);
    if (result.cancelled) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("触发器目录超过完整读取上限");
    return result;
}
QString identifier(QString value, DatabaseKind kind) {
    if (value.startsWith('`') || (kind == DatabaseKind::GreatSql && value.startsWith('"'))) {
        const auto quote = value.left(1);
        value = value.mid(1, value.size() - 2);
        value.replace(quote + quote, quote);
    }
    return value;
}
}

QJsonObject readMysqlTriggerContext(Database &db, const ConnectionProfile &profile,
                                    const CatalogNode &node, const Cancellation &cancel) {
    const auto database = node.database.isEmpty() ? profile.database : node.database;
    const bool hasOrder = !read(db,
        "SELECT COLUMN_NAME FROM information_schema.COLUMNS WHERE TABLE_SCHEMA='information_schema' "
        "AND UPPER(TABLE_NAME)='TRIGGERS' AND UPPER(COLUMN_NAME)='ACTION_ORDER'", cancel).rows.isEmpty();
    const auto result = read(db,
        "SELECT t.EVENT_OBJECT_TABLE,t.ACTION_TIMING,t.EVENT_MANIPULATION,"
        "t.COLLATION_CONNECTION,t.CHARACTER_SET_CLIENT,p.TRIGGER_NAME,@@lower_case_table_names FROM information_schema.TRIGGERS t "
        "JOIN information_schema.TRIGGERS p ON p.TRIGGER_SCHEMA=t.TRIGGER_SCHEMA "
        "AND p.EVENT_OBJECT_TABLE=t.EVENT_OBJECT_TABLE AND p.ACTION_TIMING=t.ACTION_TIMING "
        "AND p.EVENT_MANIPULATION=t.EVENT_MANIPULATION WHERE t.TRIGGER_SCHEMA=" + literal(database) +
        " AND t.TRIGGER_NAME=" + literal(node.object) + (hasOrder ? " ORDER BY p.ACTION_ORDER" : " ORDER BY p.TRIGGER_NAME"), cancel);
    if (!hasOrder && result.rows.size() > 1) fail("服务端缺少可靠的触发顺序元数据，已停止定义编辑以保留现有执行顺序");
    if (result.rows.isEmpty()) fail("触发器不存在或无权读取，请刷新目录");
    const auto &first = result.rows.front();
    QJsonArray order;
    int position = -1;
    for (const auto &row : result.rows) {
        const auto name = row[5].toString();
        if (name == node.object) position = order.size();
        order.append(name);
    }
    if (position < 0) fail("无法确认触发器执行顺序，请刷新目录");
    return {{"table", first[0].toString()}, {"timing", first[1].toString()},
            {"event", first[2].toString()}, {"collation", first[3].toString()},
            {"charset", first[4].toString()}, {"caseInsensitive", first[6].toInt()!=0}, {"order", order},
            {"previous", position > 0 ? order[position - 1].toString() : QString{}},
            {"next", position + 1 < order.size() ? order[position + 1].toString() : QString{}}};
}

QString mysqlTriggerRecreateSql(const QString &sql, const ConnectionProfile &profile,
                               const QJsonObject &context) {
    if (context.isEmpty()) return sql;
    const auto bytes = sql.toUtf8();
    const auto parsed = sql::lex(bytes.toStdString(), sql::Dialect::MySQL);
    QVector<sql::Token> tokens;
    for (const auto &token : parsed.tokens)
        if (token.kind != sql::TokenKind::Comment) tokens << token;
    const auto text = [&](int i) { return QString::fromUtf8(bytes.mid(tokens[i].begin, tokens[i].end - tokens[i].begin)); };
    const auto word = [&](int i, const char *expected) {
        return i < tokens.size() && tokens[i].kind == sql::TokenKind::Word &&
               text(i).compare(QLatin1String(expected), Qt::CaseInsensitive) == 0;
    };
    for (int i = 2; i + 5 < tokens.size(); ++i) {
        if (!word(i, "ON")) continue;
        // ON is the first keyword after the trigger timing and event. Stop at
        // this header so a table reference in the body cannot affect ordering.
        const auto timing = text(i - 2).toUpper(), event = text(i - 1).toUpper();
        int end = i + 1;
        auto table = identifier(text(end++), profile.driver);
        auto database = profile.database;
        if (end + 1 < tokens.size() && text(end) == ".") {
            database = table;
            table = identifier(text(++end), profile.driver);
            ++end;
        }
        if (!word(end, "FOR") || !word(end + 1, "EACH") || !word(end + 2, "ROW"))
            fail("触发器需要 ON 表名 FOR EACH ROW 定义");
        const auto sensitivity=context["caseInsensitive"].toBool()?Qt::CaseInsensitive:Qt::CaseSensitive;
        if (database.compare(profile.database,sensitivity)!=0 || table.compare(context["table"].toString(),sensitivity)!=0 ||
            timing != context["timing"].toString() || event != context["event"].toString() ||
            word(end + 3, "FOLLOWS") || word(end + 3, "PRECEDES")) return sql;
        const auto next = context["next"].toString(), previous = context["previous"].toString();
        if (next.isEmpty() && previous.isEmpty()) return sql;
        auto rewritten = bytes;
        rewritten.insert(tokens[end + 2].end,
            ((next.isEmpty() ? " FOLLOWS " : " PRECEDES ") +
             quoteIdentifier(next.isEmpty() ? previous : next, profile.driver)).toUtf8());
        return QString::fromUtf8(rewritten);
    }
    fail("未找到触发器的 ON 表定义");
}

void restoreMysqlTriggerContext(Database &db, const SourceDefinition &definition, const Cancellation &cancel) {
    read(db, "SET SESSION sql_mode=" + (definition.sqlMode.isEmpty() ? QString("''") : literal(definition.sqlMode)), cancel);
    const auto collation = definition.creationContext["collation"].toString();
    if (!collation.isEmpty()) read(db, "SET SESSION collation_connection=" + literal(collation), cancel);
}
}
