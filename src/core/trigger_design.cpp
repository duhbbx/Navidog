#include "navidog/trigger_design.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/sql.hpp"
#include "navidog/table_design.hpp"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>
#include <stdexcept>
namespace navidog {
namespace {
using K = DatabaseKind;
[[noreturn]] void fail(const QString &s) {
    throw std::runtime_error(s.toStdString());
}
QString lit(QString s, K k) {
    if (usesPostgresTriggers(k))
        s.replace("\\", "\\\\");
    s.replace("'", "''");
    return (usesPostgresTriggers(k) ? "E'" : k == K::SQLServer ? "N'" : "'") + s + "'";
}
QString q(const QString &s, K k) {
    return quoteIdentifier(s, k);
}
QString qualified(const QString &schema, const QString &name, K k) {
    return schema.isEmpty() ? q(name, k) : q(schema, k) + "." + q(name, k);
}
QString schema(const ConnectionProfile &p, const CatalogNode &n) {
    return n.schema.isEmpty() ? (p.driver == K::SQLite      ? QString("main")
                                 : p.driver == K::SQLServer ? QString("dbo")
                                                            : QString{})
                              : n.schema;
}
sql::Dialect dialect(K k) {
    return usesOracleTriggers(k)     ? sql::Dialect::Oracle
           : usesPostgresTriggers(k) ? sql::Dialect::PostgreSQL
                                     : scriptDialect(k);
}
QueryResult run(Database &db, const QString &sql, const Cancellation &c, int rows = 1000) {
    if (c->load())
        fail("操作已停止");
    auto r = db.executeDefinition(sql, {rows, 4 * 1024 * 1024, 1024 * 1024}, c);
    if (r.cancelled)
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
    if (r.truncated || r.cellTruncated)
        fail("触发器定义或目录超过完整读取上限");
    return r;
}
void transaction(Database &db, TransactionAction action, const Cancellation &c) {
    const auto r = db.transaction(action, c);
    if (r.cancelled)
        fail("操作已停止");
    if (!r.error.isEmpty())
        fail(r.error);
}
struct Part {
    QString name, scope;
    int begin = 0, end = 0;
};
struct Header {
    Part name, table;
    int kind = 0;
    bool replace = false;
    QString operation;
};
struct Tokens {
    QByteArray bytes;
    QVector<sql::Token> values;
    Tokens(const QString &text, K k) : bytes(text.toUtf8()) {
        auto r = sql::lex(bytes.toStdString(), dialect(k));
        if (!r.diagnostics.empty())
            fail(QString::fromStdString(r.diagnostics.front().message));
        for (auto t : r.tokens)
            if (t.kind != sql::TokenKind::Comment)
                values << t;
    }
    QString text(int i) const {
        return i >= 0 && i < values.size()
                   ? QString::fromUtf8(bytes.mid(values[i].begin, values[i].end - values[i].begin))
                   : QString{};
    }
    bool word(int i, const char *s) const {
        return i >= 0 && i < values.size() && values[i].kind == sql::TokenKind::Word &&
               text(i).compare(QLatin1String(s), Qt::CaseInsensitive) == 0;
    }
    Part part(int i, K k) const {
        if (i >= values.size())
            fail("对象名称不完整");
        Part out;
        out.begin = values[i].begin;
        auto identifier = [&](int j) {
            if (j >= values.size())
                fail("对象名称不完整");
            auto s = text(j);
            if (values[j].kind == sql::TokenKind::Identifier) {
                auto a = s.left(1);
                s = s.mid(1, s.size() - 2);
                s.replace(a == "[" ? "]]" : a + a, a == "[" ? "]" : a);
                return s;
            }
            if (values[j].kind != sql::TokenKind::Word)
                fail("对象名称无效");
            return usesOracleTriggers(k) || k == K::Db2 || k == K::H2 ? s.toUpper()
                   : usesPostgresTriggers(k)                          ? s.toLower()
                                                                      : s;
        };
        out.name = identifier(i);
        out.end = values[i].end;
        if (text(i + 1) == ".") {
            out.scope = out.name;
            out.name = identifier(i + 2);
            out.end = values[i + 2].end;
        }
        return out;
    }
};
Header header(const QString &sql, K k, const char *object = "TRIGGER") {
    Tokens ts(sql, k);
    Header h;
    h.operation = ts.text(0).toUpper();
    if (h.operation != "CREATE" && !(k == K::SQLServer && h.operation == "ALTER"))
        fail("需要完整的 CREATE 触发器定义");
    h.replace = ts.word(1, "OR") && (ts.word(2, "REPLACE") || ts.word(2, "ALTER"));
    int start = h.replace ? 3 : 1;
    if (ts.word(start, "CONSTRAINT") || ts.word(start, "TEMP") || ts.word(start, "TEMPORARY") ||
        ts.word(start, "EDITIONABLE") || ts.word(start, "NONEDITIONABLE") ||
        ts.word(start, "FORCE"))
        ++start;
    if (!ts.word(start, object))
        fail("对象定义类型不匹配");
    h.kind = start;
    int name = start + 1;
    if (ts.word(name, "IF") && ts.word(name + 1, "NOT") && ts.word(name + 2, "EXISTS"))
        name += 3;
    h.name = ts.part(name, k);
    if (QString::fromLatin1(object) != "TRIGGER")
        return h;
    for (int i = name + 1; i < ts.values.size(); ++i)
        if (ts.word(i, "ON")) {
            if (ts.word(i + 1, "DATABASE") || ts.word(i + 1, "SCHEMA") || ts.word(i + 1, "ALL") ||
                (ts.text(i + 2) == "." && ts.word(i + 3, "SCHEMA")))
                fail("此处仅管理表与视图的 DML 触发器");
            h.table = ts.part(i + 1, k);
            return h;
        }
    fail("触发器定义缺少 ON 目标表");
}
QString mode(QString text, K k, bool replace) {
    Tokens t(text, k);
    const bool existing = t.word(1, "OR") && (t.word(2, "REPLACE") || t.word(2, "ALTER"));
    auto bytes = t.bytes;
    if (k == K::H2 && t.word(1, "FORCE"))
        bytes.remove(t.values[0].end, t.values[1].end - t.values[0].end);
    if (existing)
        bytes.remove(t.values[0].end, t.values[2].end - t.values[0].end);
    const auto op = replace ? (k == K::SQLServer ? "ALTER" : "CREATE OR REPLACE") : "CREATE";
    bytes.replace(t.values[0].begin, t.values[0].end - t.values[0].begin, op);
    return QString::fromUtf8(bytes);
}
QString functionName(const QString &name, const QString &table = QString{}) {
    const auto hash =
        QString::fromLatin1(QCryptographicHash::hash(
                                (name + QChar(0) + table + QUuid::createUuid().toString()).toUtf8(),
                                QCryptographicHash::Sha256)
                                .toHex()
                                .left(8));
    return "navidog_trigger_" + hash + "_fn";
}
QString cleanOracle(QString text) {
    text = text.trimmed();
    if (text.endsWith('\n' + QString("/")))
        text.chop(2);
    return text.trimmed();
}
QStringList statements(const QString &text, K k) {
    if (usesOracleTriggers(k))
        return {cleanOracle(text)};
    if (usesPostgresTriggers(k)) {
        const auto bytes = text.toUtf8();
        const auto spans = sql::splitStatements(bytes.toStdString(), sql::Dialect::PostgreSQL);
        QStringList out;
        for (auto s : spans)
            out << QString::fromUtf8(bytes.mid(s.begin, s.end - s.begin));
        return out;
    }
    return {text.trimmed()};
}
QJsonArray sqlServerOrder(Database &db, const ConnectionProfile &p, const CatalogNode &n,
                          const Cancellation &c) {
    QJsonArray out;
    const auto id = "OBJECT_ID(" + lit(qualified(n.schema, n.object, p.driver), p.driver) + ")";
    for (const auto &event : {QString("INSERT"), QString("UPDATE"), QString("DELETE")}) {
        const auto suffix = event == "INSERT" ? "Insert" : event == "UPDATE" ? "Update" : "Delete";
        auto r = run(db,
                     "SELECT OBJECTPROPERTY(" + id + ",'ExecIsFirst" + suffix +
                         "Trigger'),OBJECTPROPERTY(" + id + ",'ExecIsLast" + suffix + "Trigger')",
                     c, 1);
        if (r.rows.size() == 1) {
            if (r.rows[0][0].toBool())
                out.append(QJsonObject{{"event", event}, {"order", "First"}});
            if (r.rows[0][1].toBool())
                out.append(QJsonObject{{"event", event}, {"order", "Last"}});
        }
    }
    return out;
}
void restoreState(Database &db, const ConnectionProfile &p, const SourceDefinition &before,
                  const CatalogNode &n, const Cancellation &c) {
    if (!before.exists)
        return;
    if (supportsTriggerState(p.driver)) {
        auto d = before;
        d.node = n;
        run(db, triggerStateSql(p, d, before.creationContext["enabled"].toBool(true)), c);
        if (usesPostgresTriggers(p.driver)) {
            const auto state = before.creationContext["state"].toString();
            if (state == "A" || state == "R")
                run(db,
                    "ALTER TABLE " + qualified(n.schema, n.key, p.driver) + " ENABLE " +
                        (state == "A" ? "ALWAYS" : "REPLICA") + " TRIGGER " + q(n.object, p.driver),
                    c);
        }
    }
    if (usesPostgresTriggers(p.driver)) {
        const auto comment = before.creationContext["comment"].toString();
        if (!comment.isEmpty())
            run(db,
                "COMMENT ON TRIGGER " + q(n.object, p.driver) + " ON " +
                    qualified(n.schema, n.key, p.driver) + " IS " + lit(comment, p.driver),
                c);
    }
    if (p.driver == K::SQLServer) {
        const auto events =
            run(db,
                "SELECT type_desc FROM sys.trigger_events WHERE object_id=OBJECT_ID(" +
                    lit(qualified(n.schema, n.object, p.driver), p.driver) + ")",
                c);
        QStringList available;
        for (const auto &row : events.rows)
            available << row[0].toString();
        for (auto value : before.creationContext["order"].toArray()) {
            auto order = value.toObject();
            if (available.contains(order["event"].toString()))
                run(db,
                    "EXEC sys.sp_settriggerorder @triggername=" +
                        lit(qualified(n.schema, n.object, p.driver), p.driver) +
                        ", @order=" + lit(order["order"].toString(), p.driver) +
                        ", @stmttype=" + lit(order["event"].toString(), p.driver),
                    c);
        }
    }
}
QString oracleErrors(Database &db, const ConnectionProfile &p, const CatalogNode &n,
                     const Cancellation &c) {
    auto r =
        run(db,
            "SELECT line,position,text FROM all_errors WHERE owner=" + lit(n.schema, p.driver) +
                " AND name=" + lit(n.object, p.driver) +
                " AND type='TRIGGER' AND attribute='ERROR' ORDER BY sequence",
            c);
    QStringList errors;
    for (const auto &row : r.rows)
        errors << QString("%1:%2 %3").arg(row[0].toString(), row[1].toString(), row[2].toString());
    return errors.join('\n');
}
} // namespace
bool usesPostgresTriggers(K k) {
    return usesPostgresCompatibleSql(k);
}
bool usesOracleTriggers(K k) {
    return usesOracleSql(k) || k == K::Dameng;
}
bool supportsCrossDatabaseTriggers(K k) {
    return k == K::SQLite || k == K::SQLServer || k == K::Db2 || k == K::H2 ||
           usesPostgresTriggers(k) || usesOracleTriggers(k);
}
bool supportsTriggerState(K k) {
    return (usesPostgresTriggers(k) && k != K::CockroachDb) || usesOracleTriggers(k) ||
           k == K::SQLServer;
}
QString triggerDesignHint(K k) {
    if (usesPostgresTriggers(k))
        return "触发器关联独立的触发函数。新建模板会在同一事务内创建函数和触发器；删除触发器保留函"
               "数。相同名称可用于不同表。保存会保留原有激活模式。服务端会核对其版本支持的事件与语"
               "法。";
    if (k == K::SQLite)
        return "SQLite 触发器随表写入自动执行，视图使用 INSTEAD "
               "OF。修改在事务中重建，失败会回滚；SQLite 没有启用／禁用操作。";
    if (k == K::SQLServer)
        return "SQL Server 使用语句级触发器和 inserted / deleted 逻辑表。编辑使用 "
               "ALTER，保留禁用状态、会话选项和 First / Last 顺序；此处管理表与视图的 DML 触发器。";
    if (usesOracleTriggers(k))
        return "触发器使用 PL/SQL 及 :NEW / :OLD。保存使用 CREATE OR "
               "REPLACE，保留禁用状态，并读取编译诊断；失败时尝试恢复原定义。";
    if (k == K::Db2)
        return "Db2 使用 SQL PL、REFERENCING "
               "和过渡变量。替换会改变创建时间，同类触发器的执行顺序可能变化；无独立启用／禁用操作"
               "。";
    if (k == K::H2)
        return "H2 触发器调用 Java 类或内嵌 Java "
               "源码，代码在数据库服务器运行，内嵌源码需要服务端提供 Java "
               "编译器。编辑需删除后重建，失败会尝试恢复；没有独立启用／禁用操作，多个触发器的顺序"
               "未定义。";
    return {};
}
QString triggerTemplate(const ConnectionProfile &p, const CatalogNode &n) {
    const auto k = p.driver;
    const auto scope = schema(p, n);
    const auto table = qualified(scope, n.key.isEmpty() ? QString("table_name") : n.key, k);
    const auto name = usesPostgresTriggers(k) ? q(n.object, k) : qualified(scope, n.object, k);
    if (usesPostgresTriggers(k)) {
        const auto fn = qualified(scope, functionName(n.object, n.key), k);
        return "CREATE FUNCTION " + fn +
               "() RETURNS trigger\nLANGUAGE plpgsql AS $navidog$\nBEGIN\n    RETURN "
               "NEW;\nEND;\n$navidog$;\n\nCREATE TRIGGER " +
               name + "\nBEFORE INSERT ON " + table + "\nFOR EACH ROW EXECUTE PROCEDURE " + fn +
               "();";
    }
    if (k == K::SQLite)
        return "CREATE TRIGGER " + name + "\nAFTER INSERT ON " +
               q(n.key.isEmpty() ? QString("table_name") : n.key, k) +
               "\nFOR EACH ROW\nBEGIN\n    SELECT 1;\nEND;";
    if (k == K::SQLServer)
        return "CREATE TRIGGER " + name + "\nON " + table +
               "\nAFTER INSERT\nAS\nBEGIN\n    SET NOCOUNT ON;\n    -- 使用 inserted / deleted "
               "逻辑表处理所有受影响的行\nEND;";
    if (usesOracleTriggers(k))
        return "CREATE OR REPLACE TRIGGER " + name + "\nBEFORE INSERT ON " + table +
               "\nFOR EACH ROW\nBEGIN\n    NULL;\nEND;";
    if (k == K::Db2)
        return "CREATE TRIGGER " + name + "\nAFTER INSERT ON " + table +
               "\nREFERENCING NEW AS new_row\nFOR EACH ROW\nBEGIN ATOMIC\n    DECLARE v_value "
               "INTEGER DEFAULT 0;\n    SET v_value = v_value;\nEND";
    return "CREATE TRIGGER " + name + "\nBEFORE INSERT ON " + table +
           "\nFOR EACH ROW AS $$\norg.h2.api.Trigger create() {\n    return new "
           "org.h2.api.Trigger() {\n        public void fire(java.sql.Connection connection, "
           "Object[] oldRow, Object[] newRow) throws java.sql.SQLException {\n        }\n    "
           "};\n}\n$$;";
}
QString triggerDropSql(const ConnectionProfile &p, const CatalogNode &n) {
    if (usesPostgresTriggers(p.driver)) {
        if (n.key.isEmpty())
            fail("请选择带有所属表的触发器");
        return "DROP TRIGGER " + q(n.object, p.driver) + " ON " +
               qualified(n.schema, n.key, p.driver);
    }
    return "DROP TRIGGER " + qualified(schema(p, n), n.object, p.driver);
}
QString triggerDefinitionSql(const ConnectionProfile &p, const CatalogNode &n) {
    const auto k = p.driver;
    const auto scope = schema(p, n);
    if (usesPostgresTriggers(k)) {
        if (n.key.isEmpty())
            fail("请选择带有所属表的触发器");
        return "SELECT pg_get_triggerdef(t.oid,false) FROM pg_trigger t JOIN pg_class c ON "
               "c.oid=t.tgrelid JOIN pg_namespace s ON s.oid=c.relnamespace WHERE NOT "
               "t.tgisinternal AND s.nspname=" +
               lit(scope, k) + " AND c.relname=" + lit(n.key, k) +
               " AND t.tgname=" + lit(n.object, k);
    }
    if (k == K::SQLite)
        return "SELECT sql FROM " + q(scope, k) +
               ".sqlite_schema WHERE type='trigger' AND name=" + lit(n.object, k);
    if (k == K::SQLServer)
        return "SELECT OBJECT_DEFINITION(OBJECT_ID(" + lit(qualified(scope, n.object, k), k) + "))";
    if (k == K::Db2)
        return "SELECT TEXT FROM SYSCAT.TRIGGERS WHERE TRIGSCHEMA=" + lit(scope, k) +
               " AND TRIGNAME=" + lit(n.object, k);
    if (k == K::H2)
        return "SCRIPT NODATA NOPASSWORDS NOSETTINGS TABLE " + qualified(scope, n.key, k);
    return "SELECT text FROM all_source WHERE owner=" + lit(scope, k) +
           " AND name=" + lit(n.object, k) + " AND type='TRIGGER' ORDER BY line";
}
CatalogResult loadTriggerCatalog(Database &db, const ConnectionProfile &p,
                                 const CatalogNode &folder, const Cancellation &c) {
    const auto k = p.driver;
    const auto scope = schema(p, folder);
    const auto table = folder.object;
    QString sql;
    if (usesPostgresTriggers(k))
        sql = "SELECT t.tgname,c.relname,s.nspname,t.tgenabled FROM pg_trigger t JOIN pg_class c "
              "ON c.oid=t.tgrelid JOIN pg_namespace s ON s.oid=c.relnamespace WHERE NOT "
              "t.tgisinternal AND s.nspname=" +
              lit(scope, k) + (table.isEmpty() ? QString{} : " AND c.relname=" + lit(table, k)) +
              " ORDER BY c.relname,t.tgname";
    else if (k == K::SQLite)
        sql = "SELECT name,tbl_name," + lit(scope, k) + ",'O' FROM " + q(scope, k) +
              ".sqlite_schema WHERE type='trigger'" +
              (table.isEmpty() ? QString{} : " AND tbl_name=" + lit(table, k)) +
              " ORDER BY tbl_name,name";
    else if (k == K::SQLServer)
        sql = "SELECT t.name,o.name,ts.name,CASE WHEN t.is_disabled=1 THEN 'D' ELSE 'O' END FROM "
              "sys.triggers t JOIN sys.objects tr ON tr.object_id=t.object_id JOIN sys.schemas ts "
              "ON ts.schema_id=tr.schema_id JOIN sys.objects o ON o.object_id=t.parent_id JOIN "
              "sys.schemas s ON s.schema_id=o.schema_id WHERE t.parent_class=1 AND "
              "t.is_ms_shipped=0 AND " +
              (table.isEmpty() ? "ts.name=" + lit(scope, k)
                               : "s.name=" + lit(scope, k) + " AND o.name=" + lit(table, k)) +
              " ORDER BY o.name,t.name";
    else if (k == K::Db2)
        sql = "SELECT TRIGNAME,TABNAME,TRIGSCHEMA,VALID FROM SYSCAT.TRIGGERS WHERE TRIGSCHEMA=" +
              lit(scope, k) + (table.isEmpty() ? QString{} : " AND TABNAME=" + lit(table, k)) +
              " ORDER BY TABNAME,TRIGNAME";
    else if (k == K::H2)
        sql = "SELECT DISTINCT TRIGGER_NAME,EVENT_OBJECT_TABLE,TRIGGER_SCHEMA,'O' FROM "
              "INFORMATION_SCHEMA.TRIGGERS WHERE TRIGGER_SCHEMA=" +
              lit(scope, k) +
              (table.isEmpty() ? QString{} : " AND EVENT_OBJECT_TABLE=" + lit(table, k)) +
              " ORDER BY EVENT_OBJECT_TABLE,TRIGGER_NAME";
    else
        sql = "SELECT trigger_name,table_name,owner,CASE WHEN status='ENABLED' THEN 'O' ELSE 'D' "
              "END FROM all_triggers WHERE owner=" +
              lit(scope, k) + " AND table_name IS NOT NULL" +
              (table.isEmpty() ? QString{} : " AND table_name=" + lit(table, k)) +
              " ORDER BY table_name,trigger_name";
    const auto result = run(db, sql, c);
    CatalogResult out;
    for (const auto &row : result.rows) {
        CatalogNode n = folder;
        n.kind = "trigger";
        n.name = n.object = row[0].toString();
        n.key = row[1].toString();
        n.schema = row[2].toString();
        n.expandable = false;
        n.detail = n.key + " · " +
                   (row[3].toString() == "D"                               ? "已禁用"
                    : row[3].toString() == "R"                             ? "REPLICA"
                    : row[3].toString() == "A"                             ? "ALWAYS"
                    : row[3].toString() == "X" || row[3].toString() == "N" ? "无效"
                                                                           : "已启用");
        out.nodes << n;
    }
    return out;
}
SourceDefinition readTriggerDefinition(Database &db, const ConnectionProfile &p,
                                       const CatalogNode &input, const Cancellation &c) {
    SourceDefinition d;
    d.node = input;
    d.node.schema = schema(p, input);
    const auto k = p.driver;
    const auto scope = d.node.schema;
    const auto rows =
        run(db, triggerDefinitionSql(p, d.node), c, usesOracleTriggers(k) ? 50000 : 1000);
    if (usesOracleTriggers(k)) {
        for (const auto &row : rows.rows)
            d.sql += row[0].toString();
        if (!d.sql.trimmed().startsWith("CREATE", Qt::CaseInsensitive))
            d.sql = "CREATE OR REPLACE " + d.sql.trimmed();
    } else if (k == K::H2) {
        for (const auto &row : rows.rows) {
            const auto text = row[0].toString();
            try {
                auto h = header(text, k);
                if (h.name.name == d.node.object &&
                    (h.name.scope.isEmpty() || h.name.scope == scope)) {
                    d.sql = text;
                    break;
                }
            } catch (const std::exception &) {
            }
        }
    } else {
        if (rows.rows.size() != 1)
            fail("触发器不存在或身份不唯一，请刷新目录");
        d.sql = rows.rows[0][0].toString();
    }
    if (d.sql.trimmed().isEmpty() || d.sql.trimmed() == "CREATE OR REPLACE")
        fail("无法读取完整触发器定义，请检查权限或加密状态");
    if (usesPostgresTriggers(k)) {
        const auto result =
            run(db,
                "SELECT "
                "c.relname,t.tgenabled,t.oid::text,t.tgfoid::text,ns.nspname,pr.proname,COALESCE("
                "obj_description(t.oid,'pg_trigger'),'') FROM pg_trigger t JOIN pg_class c ON "
                "c.oid=t.tgrelid JOIN pg_namespace s ON s.oid=c.relnamespace JOIN pg_proc pr ON "
                "pr.oid=t.tgfoid JOIN pg_namespace ns ON ns.oid=pr.pronamespace WHERE NOT "
                "t.tgisinternal AND s.nspname=" +
                    lit(scope, k) + " AND c.relname=" + lit(input.key, k) +
                    " AND t.tgname=" + lit(input.object, k),
                c, 2);
        if (result.rows.size() != 1)
            fail("触发器身份已变化，请刷新目录");
        const auto &row = result.rows[0];
        d.node.key = row[0].toString();
        const auto state = row[1].toString();
        d.creationContext = {{"table", d.node.key},
                             {"tableSchema", scope},
                             {"state", state},
                             {"enabled", state != "D"},
                             {"oid", row[2].toString()},
                             {"functionOid", row[3].toString()},
                             {"functionSchema", row[4].toString()},
                             {"functionName", row[5].toString()},
                             {"comment", row[6].toString()}};
    } else if (k == K::SQLServer) {
        const auto r =
            run(db,
                "SELECT o.name,s.name,t.is_disabled,m.uses_ansi_nulls,m.uses_quoted_identifier "
                "FROM sys.triggers t JOIN sys.objects o ON o.object_id=t.parent_id JOIN "
                "sys.schemas s ON s.schema_id=o.schema_id LEFT JOIN sys.sql_modules m ON "
                "m.object_id=t.object_id WHERE t.parent_class=1 AND t.object_id=OBJECT_ID(" +
                    lit(qualified(scope, input.object, k), k) + ")",
                c, 2);
        if (r.rows.size() != 1)
            fail("未找到 DML 触发器");
        const auto &row = r.rows[0];
        d.node.key = row[0].toString();
        d.creationContext = {{"table", d.node.key},
                             {"tableSchema", row[1].toString()},
                             {"enabled", !row[2].toBool()},
                             {"ansiNulls", row[3].toBool()},
                             {"quotedIdentifier", row[4].toBool()},
                             {"order", sqlServerOrder(db, p, d.node, c)}};
    } else if (usesOracleTriggers(k)) {
        auto r = run(db,
                     "SELECT table_name,table_owner,status,trigger_type,triggering_event FROM "
                     "all_triggers WHERE owner=" +
                         lit(scope, k) + " AND trigger_name=" + lit(input.object, k),
                     c, 2);
        if (r.rows.size() != 1)
            fail("触发器不存在");
        auto row = r.rows[0];
        if (row[0].toString().isEmpty())
            fail("此处管理表与视图的 DML 触发器");
        d.node.key = row[0].toString();
        d.creationContext = {{"table", d.node.key},
                             {"tableSchema", row[1].toString()},
                             {"enabled", row[2].toString() == "ENABLED"},
                             {"timing", row[3].toString()},
                             {"event", row[4].toString()}};
    } else if (k == K::Db2) {
        auto r = run(db,
                     "SELECT TABNAME,TABSCHEMA,QUALIFIER,FUNC_PATH,VALID FROM SYSCAT.TRIGGERS "
                     "WHERE TRIGSCHEMA=" +
                         lit(scope, k) + " AND TRIGNAME=" + lit(input.object, k),
                     c, 2);
        if (r.rows.size() != 1)
            fail("触发器不存在");
        const auto &row = r.rows[0];
        d.node.key = row[0].toString();
        d.creationContext = {{"table", d.node.key},
                             {"tableSchema", row[1].toString()},
                             {"qualifier", row[2].toString()},
                             {"path", row[3].toString()},
                             {"valid", row[4].toString()}};
    } else {
        auto h = header(d.sql, k);
        d.node.key = h.table.name;
        d.creationContext = {{"table", d.node.key}, {"tableSchema", scope}};
    }
    d.exists = true;
    return d;
}
QString triggerStateSql(const ConnectionProfile &p, const SourceDefinition &d, bool enabled) {
    if (!supportsTriggerState(p.driver))
        fail("此数据库不提供独立启用／禁用触发器操作");
    const auto &n = d.node;
    const auto table =
        qualified(d.creationContext["tableSchema"].toString(n.schema), n.key, p.driver);
    if (usesPostgresTriggers(p.driver))
        return "ALTER TABLE " + table + (enabled ? " ENABLE TRIGGER " : " DISABLE TRIGGER ") +
               q(n.object, p.driver);
    if (p.driver == K::SQLServer)
        return QString(enabled ? "ENABLE" : "DISABLE") + " TRIGGER " +
               qualified(n.schema, n.object, p.driver) + " ON " + table;
    return "ALTER TRIGGER " + qualified(n.schema, n.object, p.driver) +
           (enabled ? " ENABLE" : " DISABLE");
}
QString rewriteTriggerTarget(const QString &sql, const ConnectionProfile &p, const CatalogNode &n) {
    auto parts = statements(sql, p.driver);
    if (parts.isEmpty())
        return sql;
    auto h = header(parts.back(), p.driver);
    Tokens ts(parts.back(), p.driver);
    auto b = ts.bytes;
    b.replace(h.name.begin, h.name.end - h.name.begin,
              (usesPostgresTriggers(p.driver) ? q(n.object, p.driver)
                                              : qualified(schema(p, n), n.object, p.driver))
                  .toUtf8());
    parts.back() = QString::fromUtf8(b);
    if (parts.size() == 2 && usesPostgresTriggers(p.driver)) {
        auto f = header(parts.front(), p.driver, "FUNCTION");
        if (f.name.name.startsWith("navidog_trigger_") && f.name.name.endsWith("_fn")) {
            const auto replacement =
                qualified(schema(p, n), functionName(n.object, h.table.name), p.driver);
            auto functionBytes = parts.front().toUtf8();
            functionBytes.replace(f.name.begin, f.name.end - f.name.begin, replacement.toUtf8());
            parts.front() = QString::fromUtf8(functionBytes);
            Tokens triggerTokens(parts.back(), p.driver);
            for (int i = 0; i < triggerTokens.values.size() - 2; ++i)
                if (triggerTokens.word(i, "EXECUTE") && (triggerTokens.word(i + 1, "FUNCTION") ||
                                                         triggerTokens.word(i + 1, "PROCEDURE"))) {
                    auto fn = triggerTokens.part(i + 2, p.driver);
                    auto triggerBytes = parts.back().toUtf8();
                    triggerBytes.replace(fn.begin, fn.end - fn.begin, replacement.toUtf8());
                    parts.back() = QString::fromUtf8(triggerBytes);
                    break;
                }
        }
    }
    return parts.join(";\n\n");
}
SourceDesignResult applyTriggerChanges(const ConnectionProfile &p, const SourceDefinition &before,
                                       const CatalogNode &desired, const QString &text, bool remove,
                                       const Cancellation &c) {
    SourceDesignResult out;
    out.definition = before;
    std::unique_ptr<Database> db;
    bool tx = false, attempted = false, changed = false, commitAttempted = false;
    const auto k = p.driver;
    CatalogNode n = desired;
    n.schema = schema(p, n);
    try {
        if (!supportsCrossDatabaseTriggers(k))
            fail("此数据库不支持触发器定义设计");
        if (p.readOnly || p.http.enabled)
            fail("触发器修改需要可写的直连或 SSH 连接");
        if (remove && !before.exists)
            fail("触发器尚未创建");
        QStringList sql;
        if (!remove) {
            if (text.contains(QChar(0)) || text.toUtf8().size() > 4 * 1024 * 1024)
                fail("定义无效或超过 4 MB 上限");
            sql = statements(text, k);
            if (sql.isEmpty() || sql.size() > 2 ||
                (sql.size() == 2 && (!usesPostgresTriggers(k) || before.exists)))
                fail("一次仅保存一个触发器；新建 PostgreSQL 触发器可附带一个新触发函数");
            auto h = header(sql.back(), k);
            if (h.name.name != n.object || (!h.name.scope.isEmpty() && h.name.scope != n.schema) ||
                (usesPostgresTriggers(k) && !h.name.scope.isEmpty()))
                fail("定义中的触发器名称或 Schema 与当前对象不一致");
            if (!h.table.scope.isEmpty() && h.table.scope != n.schema &&
                (usesPostgresTriggers(k) || k == K::SQLite || k == K::H2))
                fail("触发器目标表必须位于当前 Schema");
            if (h.table.scope.isEmpty() && k != K::SQLite) {
                auto bytes = sql.back().toUtf8();
                const auto owner = before.exists
                                       ? before.creationContext["tableSchema"].toString(n.schema)
                                       : n.schema;
                bytes.replace(h.table.begin, h.table.end - h.table.begin,
                              qualified(owner, h.table.name, k).toUtf8());
                sql.back() = QString::fromUtf8(bytes);
            }
            if (before.exists && (usesPostgresTriggers(k) || k == K::SQLServer) &&
                h.table.name != before.node.key)
                fail("已有触发器不能更换所属表，请新建触发器");
            n.key = h.table.name;
            if (sql.size() == 2) {
                auto f = header(sql.front(), k, "FUNCTION");
                if (f.replace || (!f.name.scope.isEmpty() && f.name.scope != n.schema))
                    fail("附带函数必须是同 Schema 的新函数，不能替换共享函数");
                Tokens triggerTokens(sql.back(), k);
                bool referenced = false;
                for (int i = 0; i < triggerTokens.values.size() - 2; ++i)
                    if (triggerTokens.word(i, "EXECUTE") &&
                        (triggerTokens.word(i + 1, "FUNCTION") ||
                         triggerTokens.word(i + 1, "PROCEDURE"))) {
                        const auto call = triggerTokens.part(i + 2, k);
                        referenced = call.name == f.name.name &&
                                     (call.scope.isEmpty() || call.scope == n.schema);
                        if (referenced && call.scope.isEmpty()) {
                            auto bytes = sql.back().toUtf8();
                            bytes.replace(call.begin, call.end - call.begin,
                                          qualified(n.schema, call.name, k).toUtf8());
                            sql.back() = QString::fromUtf8(bytes);
                        }
                        break;
                    }
                if (!referenced)
                    fail("新建的触发函数必须由当前触发器引用");
                if (f.name.scope.isEmpty()) {
                    auto bytes = sql.front().toUtf8();
                    bytes.replace(f.name.begin, f.name.end - f.name.begin,
                                  qualified(n.schema, f.name.name, k).toUtf8());
                    sql.front() = QString::fromUtf8(bytes);
                }
                sql.front() = mode(sql.front(), k, false);
            }
            const bool replace =
                before.exists && (usesOracleTriggers(k) || k == K::SQLServer || k == K::Db2);
            sql.back() = mode(sql.back(), k, replace);
        }
        db = connectDatabase(p);
        const bool transactional =
            k == K::SQLite || usesPostgresTriggers(k) || k == K::SQLServer || k == K::Db2;
        if (transactional) {
            transaction(*db, TransactionAction::Begin, c);
            tx = true;
        }
        if (before.exists) {
            const auto fresh = readTriggerDefinition(*db, p, before.node, c);
            if (fresh.sql != before.sql || fresh.creationContext != before.creationContext)
                fail("触发器已被其他会话修改，请重新读取后核对");
        }
        if (k == K::Db2 && before.exists && !remove) {
            run(*db, "SET CURRENT SCHEMA=" + q(before.creationContext["qualifier"].toString(), k),
                c);
            QStringList path;
            for (auto item : parseIdentifierList(before.creationContext["path"].toString()))
                path << q(item, k);
            if (!path.isEmpty())
                run(*db, "SET CURRENT PATH=" + path.join(","), c);
        }
        if (k == K::SQLServer && before.exists && !remove) {
            run(*db,
                QString("SET ANSI_NULLS ") +
                    (before.creationContext["ansiNulls"].toBool() ? "ON" : "OFF"),
                c);
            run(*db,
                QString("SET QUOTED_IDENTIFIER ") +
                    (before.creationContext["quotedIdentifier"].toBool() ? "ON" : "OFF"),
                c);
        }
        attempted = true;
        if (remove ||
            (before.exists && (k == K::SQLite || usesPostgresTriggers(k) || k == K::H2))) {
            run(*db, triggerDropSql(p, before.node), c);
            changed = true;
        }
        if (!remove) {
            for (const auto &statement : sql) {
                run(*db, statement, c);
                changed = true;
            }
            if (usesOracleTriggers(k)) {
                const auto errors = oracleErrors(*db, p, n, c);
                if (!errors.isEmpty())
                    fail("触发器编译失败：\n" + errors);
            }
            restoreState(*db, p, before, n, c);
        }
        if (tx) {
            commitAttempted = true;
            transaction(*db, TransactionAction::Commit, c);
            tx = false;
        }
        out.applied = true;
        out.deleted = remove;
        out.definition.node = n;
        out.definition.exists = !remove;
        if (!remove)
            try {
                out.definition = readTriggerDefinition(*db, p, n, c);
            } catch (const std::exception &e) {
                out.refreshError = QString::fromUtf8(e.what());
                out.definition.sql = sql.back();
            }
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
        out.cancelled = c->load();
        if (usesOracleTriggers(k) && attempted && !remove && db && db->healthy()) {
            try {
                const auto diagnostics = oracleErrors(*db, p, n, cancellation());
                if (!diagnostics.isEmpty() && !out.error.contains(diagnostics))
                    out.error += "\n" + diagnostics;
            } catch (...) {
            }
        }
        if (tx && db) {
            try {
                transaction(*db, TransactionAction::Rollback, cancellation());
                out.rolledBack = !commitAttempted;
                out.partial = commitAttempted;
            } catch (...) {
                db.reset();
                out.partial = true;
            }
        } else if (attempted && !remove && db && (usesOracleTriggers(k) || k == K::H2)) {
            try {
                if (!db->healthy())
                    db = connectDatabase(p);
                if (before.exists) {
                    if (k == K::H2 && changed)
                        try {
                            run(*db, triggerDropSql(p, n), cancellation());
                        } catch (...) {
                        }
                    run(*db, mode(before.sql, k, usesOracleTriggers(k)), cancellation());
                    restoreState(*db, p, before, before.node, cancellation());
                    out.restored = true;
                } else if (changed) {
                    run(*db, triggerDropSql(p, n), cancellation());
                }
            } catch (const std::exception &recovery) {
                out.partial = true;
                out.warning = "恢复原触发器失败：" + QString::fromUtf8(recovery.what());
            }
        } else
            out.partial = attempted && !out.rolledBack && (!db || !db->healthy());
    }
    return out;
}
} // namespace navidog
