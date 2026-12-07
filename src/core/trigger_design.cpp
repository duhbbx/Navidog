#include "postgres_catalog_names.hpp"
#include "hsql_objects.hpp"
#include "derby_objects.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/query_context.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/iris_sources.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/database_sql.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/sql.hpp"
#include "quesail/table_design.hpp"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>
#include <stdexcept>
namespace quesail {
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
    return (usesOracleTriggers(k) || k==K::SapHana) ? sql::Dialect::Oracle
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
    QString name, scope, catalog;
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
                if (s.startsWith("U&\"", Qt::CaseInsensitive)) return decodeIvorySqlIdentifier(s);
                auto a = s.left(1);
                s = s.mid(1, s.size() - 2);
                s.replace(a == "[" ? "]]" : a + a, a == "[" ? "]" : a);
                return s;
            }
            if (values[j].kind != sql::TokenKind::Word)
                fail("对象名称无效");
            return usesOracleTriggers(k) || k == K::SapHana || k == K::Db2 || isH2Family(k) || k==K::HsqlDb || k==K::Derby || k==K::Firebird ? s.toUpper()
                   : usesPostgresTriggers(k)                          ? s.toLower()
                                                                      : s;
        };
        out.name = identifier(i);
        out.end = values[i].end;
        if (text(i + 1) == ".") {
            out.scope = out.name;
            out.name = identifier(i + 2);
            out.end = values[i + 2].end;
            if(k==K::CockroachDb && text(i+3)==".") {
                out.catalog=out.scope;out.scope=out.name;out.name=identifier(i+4);out.end=values[i+4].end;
            }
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
    if ((k == K::H2 || k == K::H2Legacy) && t.word(1, "FORCE"))
        bytes.remove(t.values[0].end, t.values[1].end - t.values[0].end);
    if (existing)
        bytes.remove(t.values[0].end, t.values[2].end - t.values[0].end);
    const auto op = replace ? (k == K::SQLServer ? "ALTER" : k==K::Firebird ? "CREATE OR ALTER" : "CREATE OR REPLACE") : "CREATE";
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
    return "quesail_trigger_" + hash + "_fn";
}
QString cleanOracle(QString text) {
    text = text.trimmed();
    if (text.endsWith('\n' + QString("/")))
        text.chop(2);
    return text.trimmed();
}
QStringList statements(const QString &text, K k) {
    if (k==K::HsqlDb) {
        const auto bytes=text.toUtf8();
        if (sql::splitStatements({bytes.constData(),size_t(bytes.size())},scriptDialect(k)).size()!=1)
            fail("一次仅保存一个 HyperSQL 触发器定义。");
        return {text.trimmed()};
    }
    if(k==K::SapHana) {
        const auto source=cleanOracle(text);const auto bytes=source.toUtf8();
        const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::Oracle);
        QVector<sql::Token> tokens;for(auto t:lexed.tokens)if(t.kind!=sql::TokenKind::Comment)tokens<<t;
        int last=tokens.size()-1;const auto word=[&](int i){return i<0?QString{}:QString::fromUtf8(bytes.mid(tokens[i].begin,tokens[i].end-tokens[i].begin));};
        if(word(last)==";")--last;
        if(word(last).compare("END",Qt::CaseInsensitive)!=0 || sql::splitStatements(bytes.toStdString(),sql::Dialect::Oracle).size()!=1)fail("一次仅保存一个 HANA 触发器定义");
        return {source};
    }
    if (k==K::XuguDb) {
        const auto source=cleanOracle(text);
        const auto bytes=source.toUtf8();
        if (sql::splitStatements(bytes.toStdString(),sql::Dialect::Oracle).size()!=1)
            fail("一次仅保存一个虚谷触发器定义。");
        return {source};
    }
    if (usesOracleTriggers(k))
        return {cleanOracle(text)};
    if (usesPostgresTriggers(k) || k==K::Firebird) {
        const auto bytes = text.toUtf8();
        const auto spans = sql::splitStatements(bytes.toStdString(), k==K::Firebird?sql::Dialect::Firebird:sql::Dialect::PostgreSQL);
        QStringList out;
        for (auto s : spans)
            out << QString::fromUtf8(bytes.mid(s.begin, s.end - s.begin));
        return out;
    }
    return {text.trimmed()};
}
QString derbyTriggerScope(const QString& schema,const QString& table) {
    return " FROM SYS.SYSTRIGGERS tr JOIN SYS.SYSTABLES t ON t.TABLEID=tr.TABLEID "
        "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=tr.SCHEMAID JOIN SYS.SYSSCHEMAS ts ON ts.SCHEMAID=t.SCHEMAID WHERE "+
        (table.isEmpty() ? "s.SCHEMANAME="+lit(schema,K::Derby) :
            "ts.SCHEMANAME="+lit(schema,K::Derby)+" AND t.TABLENAME="+lit(table,K::Derby));
}

SourceDefinition derbyTriggerDefinition(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                        const Cancellation& cancel) {
    const auto k=profile.driver;
    const auto when=run(db,"SELECT c.COLUMNNAME FROM SYS.SYSCOLUMNS c JOIN SYS.SYSTABLES t ON t.TABLEID=c.REFERENCEID "
        "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID WHERE s.SCHEMANAME='SYS' AND t.TABLENAME='SYSTRIGGERS' "
        "AND c.COLUMNNAME='WHENCLAUSETEXT'",cancel,2);
    const auto catalog=run(db,QString("SELECT tr.TRIGGERID,tr.EVENT,tr.FIRINGTIME,tr.TYPE,tr.STATE,tr.REFERENCEDCOLUMNS,"
        "tr.REFERENCINGOLD,tr.REFERENCINGNEW,tr.OLDREFERENCINGNAME,tr.NEWREFERENCINGNAME,tr.TRIGGERDEFINITION,")+
        (when.rows.isEmpty()?"CAST(NULL AS VARCHAR(1))":"tr.WHENCLAUSETEXT")+
        ",ts.SCHEMANAME,t.TABLENAME,t.TABLEID,tr.ACTIONSTMTID,tr.CREATIONTIMESTAMP"+
        derbyTriggerScope(node.schema,{})+" AND tr.TRIGGERNAME="+lit(node.object,k),cancel,2);
    if (catalog.rows.size()!=1) fail("Derby 触发器不存在或目录身份不唯一。");
    const auto row=catalog.rows.front();
    const auto triggerId=row.value(0).toString().trimmed(), tableId=row.value(14).toString().trimmed();
    const auto tableSchema=row.value(12).toString(), table=row.value(13).toString();
    const auto expected=node.tableProperties.value("derbyTriggerId").toString();
    if (QUuid(triggerId).isNull() || QUuid(tableId).isNull() || (!expected.isEmpty() && expected!=triggerId) ||
        (!node.key.isEmpty() && node.key!=table))
        fail("Derby 触发器目录已变化，请重新选择。");
    const QHash<QString,QString> events{{"I","INSERT"},{"U","UPDATE"},{"D","DELETE"}};
    const auto event=events.value(row.value(1).toString());
    const auto timing=row.value(2).toString();
    const auto orientation=row.value(3).toString();
    const auto body=row.value(10).toString().trimmed();
    if (event.isEmpty() || !QStringList{"A","B"}.contains(timing) || !QStringList{"R","S"}.contains(orientation) ||
        tableSchema.isEmpty() || table.isEmpty() || body.isEmpty())
        fail("Derby 未返回可验证的触发器定义。");
    const auto compilation=run(db,"SELECT s.SCHEMANAME FROM SYS.SYSSTATEMENTS t "
        "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.COMPILATIONSCHEMAID WHERE t.STMTID="+lit(row.value(15).toString(),k),cancel,2);
    const auto assigned=compilation.rows.value(0).value(0).toString();
    const auto follower=run(db,"SELECT x.TRIGGERID FROM SYS.SYSTRIGGERS x JOIN SYS.SYSTRIGGERS a ON x.TABLEID=a.TABLEID "
        "WHERE a.TRIGGERID="+lit(triggerId,k)+" AND x.TRIGGERID<>a.TRIGGERID AND x.EVENT=a.EVENT "
        "AND x.FIRINGTIME=a.FIRINGTIME AND x.TYPE=a.TYPE AND x.CREATIONTIMESTAMP>=a.CREATIONTIMESTAMP "
        "FETCH FIRST ROW ONLY",cancel,2);
    QString updates;
    const auto descriptor=row.value(5).toString();
    if (event=="UPDATE" && !descriptor.isEmpty() && descriptor!="NULL") {
        CatalogNode base;
        base.kind="table"; base.schema=tableSchema; base.object=base.name=table;
        const auto fields=readTableDefinition(db,profile,base,cancel,false);
        const auto names=derbyColumnOrdinals(descriptor,fields.columns);
        if (names.isEmpty()) fail("Derby UPDATE OF 字段定义不完整。");
        updates=" OF "+formatIdentifierList(names,k);
    }
    const auto transition=[&](bool old) -> QString {
        const auto label=row.value(old?8:9).toString();
        if (!row.value(old?6:7).toBool()) return {};
        if (label.isEmpty()) fail("Derby 触发器缺少过渡变量名称。");
        return QString(old?" OLD":" NEW")+(orientation=="S"?"_TABLE":"")+" AS "+q(label,k);
    };
    const auto references=transition(true)+transition(false);
    const auto condition=row.value(11).toString();
    SourceDefinition out;
    out.node=node;
    out.node.key=table;
    out.node.tableProperties["derbyTriggerId"]=triggerId;
    out.exists=true;
    out.sql="CREATE TRIGGER "+qualified(node.schema,node.object,k)+"\n"+
        (timing=="A"?"AFTER ":"NO CASCADE BEFORE ")+event+updates+" ON "+qualified(tableSchema,table,k)+
        (references.isEmpty()?QString{}:"\nREFERENCING"+references)+
        (orientation=="R"?"\nFOR EACH ROW":"\nFOR EACH STATEMENT")+
        (condition.trimmed().isEmpty()?QString{}:"\nWHEN ("+condition+")")+"\n"+body;
    out.creationContext={{"id",triggerId},{"tableId",tableId},{"tableSchema",tableSchema},{"table",table},
        {"event",event},{"timing",timing},{"derbyOrientation",orientation},{"derbyCompileSchema",assigned},
        {"derbyCreated",row.value(16).toString()}};
    if (row.value(4)!="E" || assigned.isEmpty() || !follower.rows.isEmpty()) {
        out.creationContext["readOnlyDefinition"]=true;
        out.creationContext["readOnlyReason"]=!follower.rows.isEmpty() ?
            "此触发器之后仍有同类触发器，重建会改变执行顺序。" :
            "此触发器已禁用或缺少原编译环境。";
    }
    return out;
}

QString hsqlRestoreOrder(const QString& sql, const SourceDefinition& baseline) {
    const auto previous=baseline.creationContext.value("hsqlPrevious").toString();
    if (previous.isEmpty() && baseline.creationContext.value("hsqlHasFollower").toBool())
        fail("此触发器排在同类触发器首位，HyperSQL 2.7 无法用原生语法恢复该位置。");
    const auto parsed=header(sql,K::HsqlDb);
    const Tokens tokens(sql,K::HsqlDb);
    auto i=parsed.kind+2;
    while (i<tokens.values.size() && tokens.values[i].begin<static_cast<size_t>(parsed.name.end)) ++i;
    auto timing=tokens.text(i++).toUpper();
    if (timing=="INSTEAD" && tokens.word(i,"OF")) ++i;
    const auto event=tokens.text(i).toUpper();
    int tableEnd=i;
    while (tableEnd<tokens.values.size() && tokens.values[tableEnd].end<=static_cast<size_t>(parsed.table.end)) ++tableEnd;
    if (tokens.word(tableEnd,"BEFORE")) fail("编辑时请保留现有触发顺序。");
    QString orientation="STATEMENT";
    for (int j=tableEnd; j<tokens.values.size(); ++j) {
        if (tokens.word(j,"FOR") && tokens.word(j+1,"EACH")) {
            orientation=tokens.text(j+2).toUpper();
            break;
        }
        if (tokens.word(j,"BEGIN") || tokens.word(j,"CALL") || tokens.word(j,"WHEN")) break;
    }
    if (timing!=baseline.creationContext.value("hsqlTiming").toString() ||
        event!=baseline.creationContext.value("hsqlEvent").toString() ||
        orientation!=baseline.creationContext.value("hsqlOrientation").toString())
        fail("已有 HyperSQL 触发器的事件、时机和执行粒度固定。");
    auto bytes=sql.toUtf8();
    // Despite the keyword, HyperSQL 2.7 inserts after the named trigger.
    if (!previous.isEmpty()) bytes.insert(parsed.table.end,(" BEFORE "+q(previous,K::HsqlDb)).toUtf8());
    return QString::fromUtf8(bytes);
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
QString xuguTriggerScope(const QString& scope) {
    return " FROM ALL_TRIGGERS t JOIN ALL_SCHEMAS s ON s.DB_ID=t.DB_ID AND s.SCHEMA_ID=t.SCHEMA_ID "
           "JOIN ALL_OBJECTS o ON o.DB_ID=t.DB_ID AND o.OBJ_ID=t.OBJ_ID AND o.OBJ_TYPE IN(5,9) "
           "JOIN ALL_SCHEMAS b ON b.DB_ID=o.DB_ID AND b.SCHEMA_ID=o.SCHEMA_ID "
           "WHERE t.DB_ID=CURRENT_DB_ID AND t.IS_SYS=FALSE AND o.DROPED=FALSE AND s.SCHEMA_NAME="+lit(scope,K::XuguDb);
}
QString oracleErrors(Database &db, const ConnectionProfile &p, const CatalogNode &n,
                     const Cancellation &c) {
    if (p.driver==K::XuguDb) {
        const auto result=run(db,"SELECT CASE WHEN t.VALID THEN 1 ELSE 0 END"+xuguTriggerScope(n.schema)+
            " AND t.TRIG_NAME="+lit(n.object,p.driver),c,2);
        return result.rows.size()==1 && result.rows[0].value(0).toBool()
            ? QString{} : QString("服务器报告虚谷触发器处于无效状态。");
    }
    if(p.driver==K::Dameng || p.driver==K::Oscar) {
        const auto r=run(db,"SELECT status FROM all_objects WHERE owner="+lit(n.schema,p.driver)+" AND object_name="+lit(n.object,p.driver)+" AND object_type='TRIGGER'",c,2);
        return r.rows.size()==1 && r.rows[0][0].toString()=="VALID"?QString{}:QString("服务器报告触发器处于无效状态");
    }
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
    return usesPostgresCompatibleSql(k) || routineSqlKind(k)==K::PostgreSQL;
}
bool usesOracleTriggers(K k) {
    return k==K::XuguDb || usesOracleSql(k) || k == K::Dameng || k==K::YashanDb || k==K::Oscar;
}
bool supportsCrossDatabaseTriggers(K k) {
    return k==K::HsqlDb || k==K::Derby || k == K::SapHana || isInterSystems(k) || k == K::SQLite || k == K::SQLServer || k == K::Db2 || (k == K::H2 || k == K::H2Legacy) || k==K::Firebird ||
           usesPostgresTriggers(k) || usesOracleTriggers(k);
}
bool supportsTriggerState(K k) {
    return k==K::SapHana || (usesPostgresTriggers(k) && k!=K::Doltgres) || usesOracleTriggers(k) ||
           k == K::SQLServer || k==K::Firebird || k==K::GreatSql || k==K::GoldenDb || k==K::Teradata;
}
QString triggerDesignHint(K k) {
    if (k==K::Derby)
        return "Derby 使用事务重建触发器。保存保留原编译 Schema，同类触发器后续顺序会受影响时仅允许查看和删除。";
    if (k==K::HsqlDb)
        return "HyperSQL 支持 SQL/PSM 与 Java 触发器。保存通过删除重建，失败时尝试恢复。已有触发器保留事件、时机和执行粒度。";
    if(k==K::XuguDb)return "虚谷 DML 触发器默认按语句执行。可用 FOR EACH ROW 逐行触发，并在代码中引用 NEW 和 OLD。";
    if(k==K::GreatSql)return "GreatSQL 新版可原位替换启用中的触发器，保留创建会话设置和执行顺序。已禁用的定义可查看，状态使用原生 ALTER TRIGGER 管理。";
    if(k==K::SapHana)return "SAP HANA SQLScript 触发器从 SYS.TRIGGERS 读取完整定义。保存使用 CREATE OR REPLACE，保留启用状态；失败时尝试恢复。启用和禁用只作用于当前表上的指定触发器。";
    if(k==K::YugabyteDb)return "YugabyteDB 默认自动提交 DDL。触发器编辑使用删除重建，失败时尝试恢复原定义和激活状态；新建失败会清理本次创建的辅助函数。删除触发器保留函数。";
    if(k==K::Cache)return "Caché 使用 SQL 新建或删除触发器，定义页读取类成员源码。";
    if(k==K::Iris)return "IRIS 触发器属于表的类。新建使用 SQL 和 ObjectScript；已有触发器编辑原代码，保留触发时机、事件、顺序和类属性，保存时编译所属类。";
    if(k==K::CockroachDb)return "CockroachDB 触发器关联独立触发函数。此版本的触发器 DDL 使用自动提交；编辑会删除重建，失败时尝试恢复原定义。新建失败会清理本次创建的辅助函数；删除触发器保留函数。";
    if(k==K::Firebird)return "Firebird DML 触发器使用 PSQL 和 NEW / OLD。保存使用 CREATE OR ALTER 原位更新，保留权限、执行顺序及激活状态；启用和禁用使用 ACTIVE / INACTIVE。";
    if(k==K::Cloudberry)
        return "Cloudberry 的表触发器受存储方式和分布式执行限制。选择普通堆表，触发函数应声明为 IMMUTABLE 并仅处理当前记录。";
    if (hasGaussDatabaseNode(k))
        return "触发器通过 EXECUTE PROCEDURE 引用现有触发函数。先在函数编辑器保存触发函数，再创建触发器。修改在事务内重建并保留激活模式。";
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
    if ((k == K::H2 || k == K::H2Legacy))
        return "H2 触发器调用 Java 类或内嵌 Java "
               "源码，代码在数据库服务器运行，内嵌源码需要服务端提供 Java "
               "编译器。编辑需删除后重建，失败会尝试恢复；没有独立启用／禁用操作，多个触发器的顺序"
               "未定义。";
    return {};
}
QString triggerTemplate(const ConnectionProfile &p, const CatalogNode &n) {
    if(isInterSystems(p.driver))return irisSourceTemplate(p,n);
    const auto k = p.driver;
    const auto scope = schema(p, n);
    const auto table = qualified(scope, n.key.isEmpty() ? QString("table_name") : n.key, k);
    const auto name = usesPostgresTriggers(k) ? q(n.object, k) : qualified(scope, n.object, k);
    if (usesPostgresTriggers(k)) {
        const auto fn = qualified(scope, functionName(n.object, n.key), k);
        if (hasGaussDatabaseNode(k))
            return "CREATE TRIGGER "+name+"\nBEFORE INSERT ON "+table+
                "\nFOR EACH ROW EXECUTE PROCEDURE "+fn+"();";
        return "CREATE FUNCTION " + fn +
               "() RETURNS trigger\nLANGUAGE plpgsql" + (k==K::Cloudberry ? " IMMUTABLE" : "") +
               " AS $quesail$\nBEGIN\n    RETURN "
               "NEW;\nEND;\n$quesail$;\n\nCREATE TRIGGER " +
               name + "\nBEFORE INSERT ON " + table + "\nFOR EACH ROW EXECUTE PROCEDURE " + fn +
               "();";
    }
    if(k==K::Firebird)return "CREATE TRIGGER "+name+" ACTIVE\nBEFORE INSERT POSITION 0 ON "+table+"\nAS\nBEGIN\n    -- 在这里编写 NEW / OLD 触发逻辑\nEND";
    if (k == K::SQLite)
        return "CREATE TRIGGER " + name + "\nAFTER INSERT ON " +
               q(n.key.isEmpty() ? QString("table_name") : n.key, k) +
               "\nFOR EACH ROW\nBEGIN\n    SELECT 1;\nEND;";
    if(k==K::SapHana)return "CREATE TRIGGER "+name+"\nBEFORE INSERT ON "+table+"\nREFERENCING NEW ROW new_row\nFOR EACH ROW\nBEGIN\n    DECLARE owned_value INTEGER;\n    owned_value := 0;\nEND";
    if (k == K::SQLServer)
        return "CREATE TRIGGER " + name + "\nON " + table +
               "\nAFTER INSERT\nAS\nBEGIN\n    SET NOCOUNT ON;\n    -- 使用 inserted / deleted "
               "逻辑表处理所有受影响的行\nEND;";
    if (usesOracleTriggers(k))
        return "CREATE OR REPLACE TRIGGER " + name + "\nBEFORE INSERT ON " + table +
               "\nFOR EACH ROW\nBEGIN\n    NULL;\nEND;";
    if (k==K::Derby)
        return "CREATE TRIGGER "+name+"\nAFTER INSERT ON "+table+"\nFOR EACH ROW\nVALUES 1";
    if (k==K::HsqlDb)
        return "CREATE TRIGGER "+name+"\nAFTER INSERT ON "+table+
            "\nFOR EACH ROW\nBEGIN ATOMIC\n    DECLARE v_value INTEGER DEFAULT 0;\n    SET v_value = v_value;\nEND";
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
    if(isInterSystems(p.driver))return irisSourceDropSql(p,n);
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
    if(k==K::CockroachDb) {
        if(n.key.isEmpty())fail("请选择带有所属表的触发器");
        return "SELECT create_statement FROM [SHOW CREATE TRIGGER "+q(n.object,k)+" ON "+qualified(scope,n.key,k)+"]";
    }
    if (usesPostgresTriggers(k)) {
        if (n.key.isEmpty())
            fail("请选择带有所属表的触发器");
        return PostgresCatalogNames(k).qualifyCatalogSql(
               "SELECT pg_catalog.pg_get_triggerdef(t.oid,false) FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON "
               "c.oid=t.tgrelid JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace WHERE NOT "
               "t.tgisinternal AND s.nspname=") +
               lit(scope, k) + " AND c.relname=" + lit(n.key, k) +
               " AND t.tgname=" + lit(n.object, k);
    }
    if(k==K::Derby)
        return "SELECT tr.TRIGGERDEFINITION,tr.EVENT,tr.FIRINGTIME,tr.TYPE,tr.STATE"+
            derbyTriggerScope(scope,{})+" AND tr.TRIGGERNAME="+lit(n.object,k);
    if(k==K::HsqlDb)
        return "SELECT ACTION_STATEMENT,EVENT_MANIPULATION,ACTION_TIMING,ACTION_ORIENTATION FROM "
            "INFORMATION_SCHEMA.TRIGGERS WHERE TRIGGER_SCHEMA="+lit(scope,k)+" AND TRIGGER_NAME="+lit(n.object,k);
    if(k==K::Dameng)return "SELECT DBMS_METADATA.GET_DDL('TRIGGER',"+lit(n.object,k)+","+lit(scope,k)+") FROM dual";
    if(k==K::Firebird)return "SELECT RDB$TRIGGER_SOURCE FROM RDB$TRIGGERS WHERE RDB$TRIGGER_NAME="+lit(n.object,k)+" AND RDB$RELATION_NAME IS NOT NULL AND COALESCE(RDB$SYSTEM_FLAG,0)=0";
    if (k == K::SQLite)
        return "SELECT sql FROM " + q(scope, k) +
               ".sqlite_schema WHERE type='trigger' AND name=" + lit(n.object, k);
    if(k==K::SapHana)return "SELECT DEFINITION FROM SYS.TRIGGERS WHERE SCHEMA_NAME="+lit(scope,k)+" AND TRIGGER_NAME="+lit(n.object,k);
    if (k == K::SQLServer)
        return "SELECT OBJECT_DEFINITION(OBJECT_ID(" + lit(qualified(scope, n.object, k), k) + "))";
    if (k == K::Db2)
        return "SELECT TEXT FROM SYSCAT.TRIGGERS WHERE TRIGSCHEMA=" + lit(scope, k) +
               " AND TRIGNAME=" + lit(n.object, k);
    if ((k == K::H2 || k == K::H2Legacy))
        return "SCRIPT NODATA NOPASSWORDS NOSETTINGS TABLE " + qualified(scope, n.key, k);
    return "SELECT text FROM all_source WHERE owner=" + lit(scope, k) +
           " AND name=" + lit(n.object, k) + " AND type='TRIGGER' ORDER BY line";
}
CatalogResult loadTriggerCatalog(Database &db, const ConnectionProfile &p,
                                 const CatalogNode &folder, const Cancellation &c) {
    if(isInterSystems(p.driver))return loadIrisSources(db,p,folder,c);
    const auto k = p.driver;
    const auto scope = schema(p, folder);
    const auto table = folder.object;
    QString sql;
    if (k==K::Derby) {
        const auto catalog=run(db,"SELECT tr.TRIGGERNAME,t.TABLENAME,s.SCHEMANAME,tr.STATE,tr.TRIGGERID,ts.SCHEMANAME"+
            derbyTriggerScope(scope,table)+" ORDER BY t.TABLENAME,tr.CREATIONTIMESTAMP,tr.TRIGGERNAME",c,10000);
        CatalogResult out;
        for (const auto& row:catalog.rows) {
            auto node=folder;
            node.kind="trigger";
            node.object=node.name=row.value(0).toString();
            node.key=row.value(1).toString();
            node.schema=row.value(2).toString();
            node.expandable=false;
            node.tableProperties["derbyTriggerId"]=row.value(4).toString().trimmed();
            node.tableProperties["derbyTriggerTableSchema"]=row.value(5).toString();
            node.detail=node.key+(row.value(3)=="E"?" · 已启用":" · 已禁用");
            if (!node.object.isEmpty() && !isSystemCatalogNode(k,node)) out.nodes<<node;
        }
        return out;
    }
    if (k==K::XuguDb) {
        const auto native=run(db,QString("SELECT t.TRIG_NAME,o.OBJ_NAME,s.SCHEMA_NAME,CASE WHEN t.ENABLE THEN 1 ELSE 0 END,")
            +"CASE WHEN t.VALID THEN 1 ELSE 0 END,t.TRIG_ID,b.SCHEMA_NAME"+
            xuguTriggerScope(scope)+(table.isEmpty()?QString{}:" AND o.OBJ_NAME="+lit(table,k)+
                " AND b.SCHEMA_NAME="+lit(scope,k))+" ORDER BY o.OBJ_NAME,t.TRIG_NAME",c,10000);
        CatalogResult out;
        for (const auto& row:native.rows) {
            auto node=folder;
            node.kind="trigger";
            node.name=node.object=row.value(0).toString();
            node.key=row.value(1).toString();
            node.schema=row.value(2).toString();
            node.detail=node.key+(row.value(3).toBool() ?
                (row.value(4).toBool()?" · 已启用":" · 无效"):" · 已禁用");
            node.tableProperties["xuguTriggerId"]=row.value(5).toString();
            node.tableProperties["xuguTriggerTableSchema"]=row.value(6).toString();
            node.expandable=false;
            out.nodes<<std::move(node);
        }
        return out;
    }
    if(k==K::CockroachDb) {
        CatalogResult out;QStringList tables;
        if(!table.isEmpty())tables<<table;
        else {
            const auto r=db.execute("SELECT table_name FROM information_schema.tables WHERE table_schema="+lit(scope,k)+" AND table_type IN ('BASE TABLE','VIEW') ORDER BY table_name",{128,1024*1024,8192},c);
            if(r.cancelled || c->load())fail("操作已停止");
            if(!r.error.isEmpty())fail(r.error);
            if(r.cellTruncated)fail("表名超过完整读取上限");
            out.truncated=r.truncated;
            for(const auto& row:r.rows)tables<<row[0].toString();
        }
        for(const auto& name:tables) {
            const auto r=run(db,"SHOW TRIGGERS FROM "+qualified(scope,name,k),c);
            for(const auto& row:r.rows) {
                if(out.nodes.size()>=1000){out.truncated=true;return out;}
                auto n=folder;n.kind="trigger";n.object=n.name=row[0].toString();n.key=name;n.schema=scope;n.expandable=false;
                n.detail=name+" · "+(row[1].toBool()?QString("已启用"):QString("已禁用"));out.nodes<<n;
            }
        }
        return out;
    }
    if(k==K::SapHana)
        sql="SELECT TRIGGER_NAME,SUBJECT_TABLE_NAME,SCHEMA_NAME,CASE WHEN IS_ENABLED='FALSE' THEN 'D' ELSE 'O' END FROM SYS.TRIGGERS WHERE SCHEMA_NAME="+lit(scope,k)+(table.isEmpty()?QString{}:" AND SUBJECT_TABLE_NAME="+lit(table,k))+" ORDER BY SUBJECT_TABLE_NAME,TRIGGER_NAME";
    else if (usesPostgresTriggers(k))
        sql = PostgresCatalogNames(k).qualifyCatalogSql(
              "SELECT t.tgname,c.relname,s.nspname,t.tgenabled FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c "
              "ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace WHERE NOT "
              "t.tgisinternal AND s.nspname=") +
              lit(scope, k) + (table.isEmpty() ? QString{} : " AND c.relname=" + lit(table, k)) +
              " ORDER BY c.relname,t.tgname";
    else if(k==K::Firebird)
        sql="SELECT TRIM(RDB$TRIGGER_NAME),TRIM(RDB$RELATION_NAME),CAST('' AS VARCHAR(1)),CASE WHEN RDB$TRIGGER_INACTIVE=1 THEN 'D' ELSE 'O' END FROM RDB$TRIGGERS WHERE RDB$RELATION_NAME IS NOT NULL AND COALESCE(RDB$SYSTEM_FLAG,0)=0"+
            (table.isEmpty()?QString{}:" AND RDB$RELATION_NAME="+lit(table,k))+" ORDER BY 2,1";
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
    else if (isH2Family(k) || k==K::HsqlDb)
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
    if(isInterSystems(p.driver))return readIrisSource(db,p,input,c);
    SourceDefinition d;
    d.node = input;
    d.node.schema = schema(p, input);
    const auto k = p.driver;
    const auto scope = d.node.schema;
    if (k==K::Derby) return derbyTriggerDefinition(db,p,d.node,c);
    if (k==K::HsqlDb) {
        const auto identity=run(db,"SELECT EVENT_OBJECT_SCHEMA,EVENT_OBJECT_TABLE,EVENT_MANIPULATION,ACTION_TIMING,"
            "ACTION_ORIENTATION,ACTION_ORDER FROM INFORMATION_SCHEMA.TRIGGERS WHERE TRIGGER_SCHEMA="+lit(scope,k)+
            " AND TRIGGER_NAME="+lit(input.object,k),c,2);
        if (identity.rows.size()!=1) fail("HyperSQL 触发器不存在或目录不可见。");
        const auto row=identity.rows.front();
        const auto tableName=row.value(1).toString();
        const auto event=row.value(2).toString();
        auto timing=row.value(3).toString();
        if (timing=="INSTEAD OF") timing="INSTEAD";
        const auto orientation=row.value(4).toString();
        const auto order=row.value(5).toLongLong();
        if (scope!=row.value(0).toString() || (!input.key.isEmpty() && tableName!=input.key) ||
            !QStringList{"INSERT","UPDATE","DELETE"}.contains(event) ||
            !QStringList{"BEFORE","AFTER","INSTEAD"}.contains(timing) ||
            !QStringList{"ROW","STATEMENT"}.contains(orientation))
            fail("HyperSQL 触发器与目录身份不一致。");
        d.node.key=tableName;
        d.sql=readHsqlStructure(db,d.node,c).value(0);
        const auto source=header(d.sql,k);
        if (source.table.name!=tableName || source.table.scope!=scope)
            fail("HyperSQL 触发器 SQL 指向其他表。");
        const auto peers=run(db,"SELECT TRIGGER_NAME,ACTION_ORDER FROM INFORMATION_SCHEMA.TRIGGERS "
            "WHERE TRIGGER_SCHEMA="+lit(scope,k)+" AND EVENT_OBJECT_SCHEMA="+lit(scope,k)+
            " AND EVENT_OBJECT_TABLE="+lit(tableName,k)+" AND EVENT_MANIPULATION="+lit(event,k)+
            " AND ACTION_TIMING="+lit(row.value(3).toString(),k)+" AND ACTION_ORIENTATION="+lit(orientation,k)+
            " ORDER BY ACTION_ORDER",c,10000);
        QString previous;
        bool hasFollower=false;
        for (const auto& peer : peers.rows) {
            const auto position=peer.value(1).toLongLong();
            if (position<order) previous=peer.value(0).toString();
            if (position>order) hasFollower=true;
        }
        d.creationContext={{"table",tableName},{"tableSchema",scope},{"timing",timing},{"event",event},{"hsqlTiming",timing},{"hsqlEvent",event},
            {"hsqlOrientation",orientation},{"hsqlPrevious",previous},{"hsqlHasFollower",hasFollower}};
        if (previous.isEmpty() && hasFollower) {
            d.creationContext["readOnlyDefinition"]=true;
            d.creationContext["readOnlyReason"]="此触发器排在同类首位，HyperSQL 2.7 无法在重建时恢复该位置。";
        }
        d.exists=true;
        return d;
    }
    if(k==K::SapHana) {
        const auto r=run(db,"SELECT DEFINITION,SUBJECT_TABLE_SCHEMA,SUBJECT_TABLE_NAME,TRIGGER_OID,IS_VALID,IS_ENABLED FROM SYS.TRIGGERS WHERE SCHEMA_NAME="+lit(scope,k)+" AND TRIGGER_NAME="+lit(input.object,k),c,2);
        if(r.rows.size()!=1 || r.rows[0][0].toString().trimmed().isEmpty())fail("无法唯一读取 HANA 触发器完整定义");
        const auto& row=r.rows[0];const auto expected=input.tableProperties.value("triggerOid").toString();
        if(!expected.isEmpty() && expected!=row[3].toString())fail("触发器 OID 已变化，请刷新目录");
        d.sql=row[0].toString();d.node.key=row[2].toString();d.node.tableProperties["triggerOid"]=row[3].toString();
        d.creationContext={{"tableSchema",row[1].toString()},{"table",row[2].toString()},{"oid",row[3].toString()},{"valid",row[4].toString()},{"enabled",row[5].toString().compare("TRUE",Qt::CaseInsensitive)==0}};
        d.exists=true;return d;
    }
    if (k==K::XuguDb) {
        const auto native=run(db,QString("SELECT t.DEFINE,t.TRIG_ID,o.OBJ_NAME,b.SCHEMA_NAME,CASE WHEN t.ENABLE THEN 1 ELSE 0 END,")
            +"CASE WHEN t.VALID THEN 1 ELSE 0 END,t.CREATE_TIME"+
            xuguTriggerScope(scope)+" AND t.TRIG_NAME="+lit(input.object,k),c,2);
        if (native.rows.size()!=1 || native.rows.front().size()!=7) fail("未能唯一读取虚谷触发器。");
        const auto& row=native.rows.front();
        const auto id=row[1].toString();
        const auto expected=input.tableProperties.value("xuguTriggerId").toString();
        if (id.isEmpty() || (!expected.isEmpty() && expected!=id)) fail("触发器身份已变化，请刷新目录。");
        d.sql=row[0].toString().trimmed();
        if (d.sql.startsWith("TRIGGER ",Qt::CaseInsensitive)) d.sql.prepend("CREATE ");
        if (d.sql.isEmpty()) fail("服务器未返回完整触发器定义。");
        const auto parsed=header(d.sql,k);
        if (parsed.name.name!=input.object || parsed.table.name!=row[2].toString() ||
            (!parsed.table.scope.isEmpty() && parsed.table.scope!=row[3].toString()))
            fail("目录中触发器定义与对象身份不一致。");
        d.node.key=row[2].toString();
        d.node.tableProperties["xuguTriggerId"]=id;
        d.creationContext={{"tableSchema",row[3].toString()},{"table",d.node.key},{"id",id},
            {"enabled",row[4].toBool()},{"valid",row[5].toBool()},{"created",row[6].toString()}};
        d.exists=true;
        return d;
    }
    if(k==K::Oscar){
        const auto r=run(db,"SELECT DESCRIPTION,TRIGGER_BODY,TABLE_OWNER,TABLE_NAME,STATUS,TRIGGER_TYPE,TRIGGERING_EVENT,REFERENCING_NAMES,WHEN_CLAUSE FROM ALL_TRIGGERS WHERE OWNER="+lit(scope,k)+" AND TRIGGER_NAME="+lit(input.object,k),c,2);
        if(r.rows.size()!=1)fail("触发器不存在或身份不唯一");const auto& row=r.rows[0];
        const auto body=row[1].toString().trimmed(),condition=row[8].toString().trimmed();
        if(body.isEmpty())fail("无权读取完整触发器源码");
        d.node.key=row[3].toString();d.creationContext={{"tableSchema",row[2].toString()},{"table",row[3].toString()},{"enabled",row[4].toString()=="ENABLED"},{"timing",row[5].toString()},{"event",row[6].toString()}};
        if(body.startsWith("CREATE",Qt::CaseInsensitive))d.sql=body;
        else {
            const auto timing=row[5].toString().trimmed().toUpper();auto event=row[6].toString().trimmed().toUpper();
            if(!QStringList{"BEFORE EACH ROW","AFTER EACH ROW","BEFORE STATEMENT","AFTER STATEMENT"}.contains(timing) || !QRegularExpression("^(INSERT|UPDATE|DELETE)( OR (INSERT|UPDATE|DELETE))*$").match(event).hasMatch())fail("此神通触发器类型无法完整还原，请使用专用 SQL 管理");
            if(event.contains("UPDATE")){
                const auto native=run(db,"SELECT t.baseobjid,t.tgattr FROM sys_trigger t JOIN sys_namespace ns ON ns.oid=t.tgnamespace WHERE ns.nspname="+lit(scope,k)+" AND t.tgname="+lit(input.object,k),c,2);
                if(native.rows.size()!=1)fail("无法完整读取神通触发器列范围");
                const auto attrs=native.rows[0][1].toString().split(QRegularExpression("[,\\s{}\\[\\]]+"),Qt::SkipEmptyParts);
                if(!attrs.isEmpty()){
                    const auto columns=run(db,"SELECT attnum,attname FROM sys_attribute WHERE attrelid="+lit(native.rows[0][0].toString(),k)+" AND attnum>0 ORDER BY attnum",c);QMap<int,QString> names;
                    for(const auto& col:columns.rows)names[col[0].toInt()]=col[1].toString();QStringList selected;
                    for(const auto& attr:attrs){bool ok=false;const int index=attr.toInt(&ok);if(!ok || !names.contains(index) || names[index].isEmpty())fail("神通触发器的 UPDATE OF 列范围不完整");selected<<q(names[index],k);}
                    event.replace("UPDATE","UPDATE OF "+selected.join(", "));
                }
            }
            const bool opaque=condition.startsWith('{');
            if(opaque){
                // Older OSCAR returns a serialized node tree here, and SYS_GET_EXPR
                // cannot resolve the two OLD/NEW relations. Never replay it as SQL.
                const QString reason="当前神通服务器未返回可还原的 WHEN 条件 SQL。此页仅显示触发器主体，不能保存；启用、禁用、属性和删除仍可使用。请使用厂商工具维护完整定义。";
                d.creationContext["readOnlyDefinition"]=true;d.creationContext["readOnlyReason"]=reason;d.creationContext["whenInternal"]=condition;
                d.sql="-- "+reason+"\n"+body;
            }else{
                const auto rowClause=timing.contains("EACH ROW")?"\n"+row[7].toString().trimmed()+"\nFOR EACH ROW":QString{};
                d.sql="CREATE OR REPLACE TRIGGER "+qualified(scope,input.object,k)+"\n"+(timing.startsWith("BEFORE")?"BEFORE ":"AFTER ")+event+" ON "+qualified(row[2].toString(),row[3].toString(),k)+rowClause+"\n"+(condition.isEmpty()?QString{}:"WHEN ("+condition+")\n")+body;
            }
        }
        if(!d.creationContext.value("readOnlyDefinition").toBool()){const auto found=header(d.sql,k);if(found.name.name!=input.object || (!found.name.scope.isEmpty() && found.name.scope!=scope))fail("触发器源码身份与目录不一致");}
        d.exists=true;return d;
    }
    const auto rows =
        run(db, triggerDefinitionSql(p, d.node), c, usesOracleTriggers(k) ? 50000 : 1000);
    if (usesOracleTriggers(k)) {
        for (const auto &row : rows.rows)
            d.sql += row[0].toString();
        if (!d.sql.trimmed().startsWith("CREATE", Qt::CaseInsensitive))
            d.sql = "CREATE OR REPLACE " + d.sql.trimmed();
    } else if ((k == K::H2 || k == K::H2Legacy)) {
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
    if(k==K::Firebird) {
        const auto r=run(db,"SELECT TRIM(RDB$RELATION_NAME),RDB$TRIGGER_INACTIVE,RDB$TRIGGER_TYPE,RDB$TRIGGER_SEQUENCE,RDB$VALID_BLR FROM RDB$TRIGGERS WHERE RDB$TRIGGER_NAME="+lit(input.object,k)+" AND RDB$RELATION_NAME IS NOT NULL AND COALESCE(RDB$SYSTEM_FLAG,0)=0",c,2);
        if(r.rows.size()!=1)fail("触发器不存在或身份发生变化");
        const auto& row=r.rows[0];d.node.key=row[0].toString();
        int encoded=row[2].toInt()+1;const bool after=(encoded&1)!=0;
        QStringList events;const QStringList names{QString{},"INSERT","UPDATE","DELETE"};
        for(int shift:{1,3,5}){const auto event=(encoded>>shift)&3;if(event)events<<names[event];}
        if(events.isEmpty() || encoded>=128)fail("此处只管理表和视图的 DML 触发器");
        QString security;
        const auto match=QRegularExpression("(?:V|^)([0-9]+)\\.").match(db.serverVersion());
        if(match.hasMatch() && match.captured(1).toInt()>=4) {
            const auto r2=run(db,"SELECT RDB$SQL_SECURITY FROM RDB$TRIGGERS WHERE RDB$TRIGGER_NAME="+lit(input.object,k),c,2);
            if(r2.rows.size()!=1)fail("未能读取触发器 SQL SECURITY");
            if(!r2.rows[0][0].isNull())security=r2.rows[0][0].toBool()?"\nSQL SECURITY DEFINER":"\nSQL SECURITY INVOKER";
        }
        d.creationContext={{"table",d.node.key},{"tableSchema",QString{}},{"enabled",row[1].toInt()==0},
            {"timing",after?"AFTER":"BEFORE"},{"event",events.join(" OR ")},{"position",row[3].toString()},
            {"valid",row[4].toString()}};
        d.sql="CREATE OR ALTER TRIGGER "+q(input.object,k)+(row[1].toInt()==0?" ACTIVE":" INACTIVE")+"\n"+
            (after?"AFTER ":"BEFORE ")+events.join(" OR ")+" POSITION "+row[3].toString()+" ON "+q(d.node.key,k)+security+"\nAS\n"+d.sql.trimmed().remove(QRegularExpression("^AS\\b\\s*",QRegularExpression::CaseInsensitiveOption));
        d.exists=true;return d;
    }
    if(k==K::CockroachDb) {
        const auto state=run(db,"SELECT enabled FROM [SHOW TRIGGERS FROM "+qualified(scope,input.key,k)+"] WHERE trigger_name="+lit(input.object,k),c,2);
        if(state.rows.size()!=1)fail("触发器身份已变化，请刷新目录");
        d.node.key=input.key;
        d.creationContext={{"table",input.key},{"tableSchema",scope},{"enabled",state.rows[0][0].toBool()}};
        const auto function=db.executeBound(
            "SELECT f.oid::text,n.nspname,f.proname FROM pg_catalog.pg_trigger t "
            "JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace "
            "JOIN pg_catalog.pg_proc f ON f.oid=t.tgfoid JOIN pg_catalog.pg_namespace n ON n.oid=f.pronamespace "
            "WHERE s.nspname=$1 AND c.relname=$2 AND t.tgname=$3",{scope,input.key,input.object},{2,8192,2048},c);
        if (function.cancelled || c->load()) fail("操作已停止");
        if (function.error.isEmpty() && !function.truncated && !function.cellTruncated && function.rows.size()==1) {
            const auto row=function.rows.front();
            d.creationContext["functionOid"]=row.value(0).toString();
            d.creationContext["functionSchema"]=row.value(1).toString();
            d.creationContext["functionName"]=row.value(2).toString();
        }
        d.exists=true;
        return d;
    }
    if (usesPostgresTriggers(k)) {
        const auto result =
            run(db, PostgresCatalogNames(k).qualifyCatalogSql(
                "SELECT "
                "c.relname,t.tgenabled,t.oid::text,t.tgfoid::text,ns.nspname,pr.proname,COALESCE("
                "pg_catalog.obj_description(t.oid,'pg_trigger'),'') FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON "
                "c.oid=t.tgrelid JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace JOIN pg_catalog.pg_proc pr ON "
                "pr.oid=t.tgfoid JOIN pg_catalog.pg_namespace ns ON ns.oid=pr.pronamespace WHERE NOT "
                "t.tgisinternal AND s.nspname=") +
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
                     (k==K::Dameng?QString("SELECT table_name,table_owner,status,'','' FROM "):QString("SELECT table_name,table_owner,status,trigger_type,triggering_event FROM "))+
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
    if (p.driver==K::Teradata) {
        if (n.kind!="trigger" || n.database.isEmpty() || n.object.isEmpty() || isSystemCatalogNode(p.driver,n))
            fail("请选择 Teradata 用户数据库中的触发器。");
        return "ALTER TRIGGER "+qualified(n.database,n.object,p.driver)+(enabled?" ENABLED":" DISABLED");
    }
    if (p.driver == K::GreatSql || p.driver == K::GoldenDb) {
        const auto database = n.database.isEmpty() ? p.database : n.database;
        if (n.kind != "trigger" || database.isEmpty() || n.object.isEmpty())
            fail("请选择数据库下的触发器。");
        return "ALTER TRIGGER " + qualified(database,n.object,p.driver==K::GoldenDb ? K::Oracle : p.driver) +
               (enabled ? " ENABLE" : " DISABLE");
    }
    const auto table =
        qualified(d.creationContext["tableSchema"].toString(n.schema), n.key, p.driver);
    if (usesPostgresTriggers(p.driver))
        return "ALTER TABLE " + table + (enabled ? " ENABLE TRIGGER " : " DISABLE TRIGGER ") +
               q(n.object, p.driver);
    if(p.driver==K::SapHana)return "ALTER TABLE "+table+(enabled?" ENABLE TRIGGER ":" DISABLE TRIGGER ")+q(n.object,p.driver);
    if(p.driver==K::Firebird)return "ALTER TRIGGER "+q(n.object,p.driver)+(enabled?" ACTIVE":" INACTIVE");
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
        if (f.name.name.startsWith("quesail_trigger_") && f.name.name.endsWith("_fn")) {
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
    if(isInterSystems(p.driver))return applyIrisSource(p,before,desired,text,remove,c);
    SourceDesignResult out;
    out.definition = before;
    std::unique_ptr<Database> db;
    bool tx = false, attempted = false, changed = false, commitAttempted = false, triggerCreated=false;
    QString createdHelper;
    const bool generic=isGenericJdbc(p.driver) && genericJdbcPostgresObject(desired);
    auto syntax=p;
    if (generic) syntax.driver=K::PostgreSQL;
    const auto k=syntax.driver;
    CatalogNode n = desired;
    n.schema = schema(syntax, n);
    try {
        if (!supportsCrossDatabaseTriggers(k))
            fail("此数据库不支持触发器定义设计");
        if (p.readOnly || p.http.enabled)
            fail("触发器修改需要可写的直连或 SSH 连接");
        if (remove && !before.exists)
            fail("触发器尚未创建");
        if (generic && before.exists && (before.node.database!=n.database || before.node.schema!=n.schema ||
            before.node.kind!=n.kind || before.node.object!=n.object || before.node.key!=n.key))
            fail("JDBC 触发器身份已变化，请重新读取。");
        if(!remove && before.creationContext["readOnlyDefinition"].toBool())fail(before.creationContext["readOnlyReason"].toString());
        QStringList sql;
        if (!remove) {
            if (text.contains(QChar(0)) || text.toUtf8().size() > 4 * 1024 * 1024)
                fail("定义无效或超过 4 MB 上限");
            sql = statements(text, k);
            if (sql.isEmpty() || sql.size() > 2 ||
                (sql.size() == 2 && (!usesPostgresTriggers(k) || before.exists)))
                fail("一次仅保存一个触发器；新建 PostgreSQL 触发器可附带一个新触发函数");
            auto h = header(sql.back(), k);
            if (generic && !h.table.catalog.isEmpty())
                fail("JDBC 触发器需要使用同一数据库中的 Schema 和表名。");
            if(!h.table.catalog.isEmpty() && h.table.catalog!=p.database)fail("触发器目标表必须位于当前数据库");
            if (h.name.name != n.object || (!h.name.scope.isEmpty() && h.name.scope != n.schema) ||
                (usesPostgresTriggers(k) && !h.name.scope.isEmpty()))
                fail("定义中的触发器名称或 Schema 与当前对象不一致");
            if (!h.table.scope.isEmpty() && h.table.scope != n.schema &&
                (usesPostgresTriggers(k) || k==K::SQLite || k==K::HsqlDb || isH2Family(k)))
                fail("触发器目标表必须位于当前 Schema");
            if (k==K::XuguDb) {
                if (n.schema.isEmpty() || isSystemCatalogNode(k,n) ||
                    (!h.table.scope.isEmpty() && h.table.scope!=before.creationContext["tableSchema"].toString(n.schema)) ||
                    (before.exists && h.table.name!=before.node.key))
                    fail("请选择原模式中的虚谷触发器及所属表。");
                if (QRegularExpression(R"(\bTRIGGER\s+IF\s+NOT\s+EXISTS\b)",QRegularExpression::CaseInsensitiveOption).match(sql.back()).hasMatch())
                    fail("保存触发器时请移除 IF NOT EXISTS。");
            }
            if (k==K::Derby && before.exists &&
                (h.table.name!=before.node.key || (!h.table.scope.isEmpty() && h.table.scope!=before.creationContext.value("tableSchema").toString())))
                fail("编辑 Derby 触发器时请保留原所属表。");
            if (h.table.scope.isEmpty() && k != K::SQLite) {
                auto bytes = sql.back().toUtf8();
                const auto owner = before.exists
                                       ? before.creationContext["tableSchema"].toString(n.schema)
                                       : n.schema;
                bytes.replace(h.table.begin, h.table.end - h.table.begin,
                              qualified(owner, h.table.name, k).toUtf8());
                sql.back() = QString::fromUtf8(bytes);
            }
            if (before.exists && (usesPostgresTriggers(k) || k == K::SQLServer || k==K::Firebird || k==K::SapHana || k==K::HsqlDb) &&
                (h.table.name != before.node.key || (k==K::SapHana && !h.table.scope.isEmpty() && h.table.scope!=before.creationContext["tableSchema"].toString())))
                fail("已有触发器不能更换所属表，请新建触发器");
            n.key = h.table.name;
            if (sql.size() == 2) {
                if (hasGaussDatabaseNode(k)) fail("请先单独保存触发函数，再保存引用它的触发器。");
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
                before.exists && (usesOracleTriggers(k) || k == K::SQLServer || k == K::Db2 || k==K::Firebird || k==K::SapHana);
            sql.back() = mode(sql.back(), k, replace);
            if(k==K::SapHana && sql.back().trimmed().endsWith(';')){sql.back()=sql.back().trimmed();sql.back().chop(1);}
        }
        auto connection = p;
        if (generic) connection.advanced.initialSql.clear();
        if (k==K::Derby) {
            if (n.schema.isEmpty() || isSystemCatalogNode(k,n)) fail("请选择 Derby 用户触发器。");
            connection.advanced.initialSql.clear();
        }
        if (k==K::HsqlDb) {
            if (n.schema.isEmpty() || isSystemCatalogNode(k,n)) fail("请选择 HyperSQL 用户触发器。");
            connection.advanced.initialSql.clear();
            if (before.exists && !remove) sql.back()=hsqlRestoreOrder(sql.back(),before);
        }
        if (k==K::IvorySql || k==K::XuguDb || hasGaussDatabaseNode(k)) {
            if (!n.database.isEmpty()) connection.database=n.database;
            connection.advanced.initialSql.clear();
        }
        db = connectDatabase(connection);
        if (generic) requireGenericJdbcPostgresScope(*db,n,c,true);
        if (k==K::Derby) {
            const auto compiler=before.exists && !remove ? before.creationContext.value("derbyCompileSchema").toString() : n.schema;
            if (compiler.isEmpty()) fail("无法确认 Derby 触发器的编译 Schema。");
            applyQuerySchema(*db,connection,compiler,c);
            run(*db,"SET ISOLATION SERIALIZABLE",c);
        }
        if (k==K::HsqlDb) applyQuerySchema(*db,connection,n.schema,c);
        if (k==K::XuguDb) {
            if (n.schema.isEmpty() || isSystemCatalogNode(k,n)) fail("请选择虚谷用户触发器。");
            applyQuerySchema(*db,p,n.schema,c);
        }
        if (hasGaussDatabaseNode(k)) {
            if (isSystemCatalogNode(k,n)) fail("系统触发器仅供查看。");
            n.database=requirePostgresJdbcDatabase(*db,n.database,c);
        }
        // CockroachDB trigger DDL requires autocommit; YugabyteDB DDL is
        // independently committed unless its optional server feature is enabled.
        // Failed rebuilds restore the old trigger below instead of claiming rollback.
        const bool transactional =
            k == K::SQLite || (usesPostgresTriggers(k) && k!=K::CockroachDb && k!=K::YugabyteDb) || k == K::SQLServer || k == K::Db2 || k==K::Firebird || k==K::Derby;
        if (transactional) {
            if(k==K::Firebird)db->setAutoCommit(false);
            if (hasGaussDatabaseNode(k)) gaussTransaction(*db,TransactionAction::Begin,c);
            else transaction(*db, TransactionAction::Begin, c);
            tx = true;
            if (generic) {
                run(*db,"SET LOCAL search_path = pg_catalog",c);
                run(*db,"LOCK TABLE "+qualified(n.schema,n.key,k)+" IN SHARE ROW EXCLUSIVE MODE",c);
            }
            if (k==K::IvorySql) {
                run(*db, "SET LOCAL ivorysql.identifier_case_switch = normal", c);
                if (before.exists)
                    run(*db, "LOCK TABLE "+qualified(n.schema,before.node.key,k)+" IN SHARE ROW EXCLUSIVE MODE",c);
            }
        }
        if (before.exists) {
            const auto fresh = readTriggerDefinition(*db, syntax, before.node, c);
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
            (before.exists && (k==K::SQLite || usesPostgresTriggers(k) || isH2Family(k) || k==K::HsqlDb || k==K::Derby))) {
            run(*db, triggerDropSql(syntax, before.node), c);
            changed = true;
        }
        if (!remove) {
            for (const auto &statement : sql) {
                run(*db, statement, c);
                if((k==K::CockroachDb || k==K::YugabyteDb) && sql.size()==2 && statement==sql.front()) {
                    const auto f=header(statement,k,"FUNCTION");
                    createdHelper=qualified(n.schema,f.name.name,k)+"()";
                }
                if(statement==sql.back())triggerCreated=true;
                changed = true;
            }
            if (usesOracleTriggers(k)) {
                const auto errors = oracleErrors(*db, p, n, c);
                if (!errors.isEmpty())
                    fail("触发器编译失败：\n" + errors);
            }
            restoreState(*db, syntax, before, n, c);
            if (k==K::Derby) n.tableProperties.remove("derbyTriggerId");
            if (k==K::XuguDb) n.tableProperties.remove("xuguTriggerId");
            if(k==K::SapHana){n.tableProperties.remove("triggerOid");const auto checked=readTriggerDefinition(*db,p,n,c);if(checked.creationContext.value("valid").toString().compare("TRUE",Qt::CaseInsensitive)!=0)fail("服务器报告触发器处于无效状态");}
            if (generic) {
                const auto saved=readTriggerDefinition(*db,syntax,n,c);
                if (before.exists && (saved.creationContext.value("state")!=before.creationContext.value("state") ||
                    saved.creationContext.value("comment")!=before.creationContext.value("comment")))
                    fail("触发器状态或注释未能保留，本次修改已取消。");
            }
        }
        if (tx) {
            commitAttempted = true;
            if (hasGaussDatabaseNode(k)) gaussTransaction(*db,TransactionAction::Commit,c);
            else transaction(*db, TransactionAction::Commit, c);
            tx = false;
        }
        out.applied = true;
        out.deleted = remove;
        out.definition.node = n;
        out.definition.exists = !remove;
        if (!remove)
            try {
                if (generic) run(*db,"SET search_path = pg_catalog",c);
                out.definition = readTriggerDefinition(*db, syntax, n, c);
                if(out.definition.creationContext.value("readOnlyDefinition").toBool())out.warning=out.definition.creationContext["readOnlyReason"].toString();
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
                if (hasGaussDatabaseNode(k)) gaussTransaction(*db,TransactionAction::Rollback,cancellation());
                else transaction(*db, TransactionAction::Rollback, cancellation());
                out.rolledBack = !commitAttempted;
                out.partial = commitAttempted;
            } catch (...) {
                db.reset();
                out.partial = true;
            }
        } else if (attempted && !remove && k==K::HsqlDb && db) {
            if (!db->healthy()) out.partial=true;
            if (before.exists && changed) {
                try {
                    if (!db->healthy()) db=connectDatabase(p);
                    if (triggerCreated) run(*db,triggerDropSql(p,n),cancellation());
                    run(*db,hsqlRestoreOrder(before.sql,before),cancellation());
                    out.restored=true;
                } catch (const std::exception& recovery) {
                    out.partial=true;
                    out.error+="\n恢复原触发器失败："+QString::fromUtf8(recovery.what());
                }
            }
        } else if (attempted && !remove && db && (usesOracleTriggers(k) || (k == K::H2 || k == K::H2Legacy) || k==K::CockroachDb || k==K::YugabyteDb || k==K::SapHana)) {
            try {
                if (!db->healthy()){out.partial=true;db = connectDatabase(p);}
                if (before.exists) {
                    if (((k == K::H2 || k == K::H2Legacy) || k==K::CockroachDb || k==K::YugabyteDb) && changed)
                        try {
                            run(*db, triggerDropSql(p, n), cancellation());
                        } catch (...) {
                        }
                    run(*db, mode(before.sql, k, usesOracleTriggers(k) || k==K::SapHana), cancellation());
                    restoreState(*db, p, before, before.node, cancellation());
                    out.restored = true;
                } else if(!changed && (k==K::SapHana || usesOracleTriggers(k))){out.partial|=out.cancelled || !db->healthy();}
                else if (changed && ((k!=K::CockroachDb && k!=K::YugabyteDb) || triggerCreated)) {
                    run(*db, triggerDropSql(p, n), cancellation());
                }
            } catch (const std::exception &recovery) {
                out.partial = true;
                out.warning = "恢复原触发器失败：" + QString::fromUtf8(recovery.what());
            }
        } else
            out.partial = attempted && !out.rolledBack && (!db || !db->healthy());
    }
    if(!out.applied && !createdHelper.isEmpty() && db) {
        try {run(*db,"DROP FUNCTION "+createdHelper,cancellation());}
        catch(const std::exception& e) {out.partial=true;out.warning+="\n清理本次新建触发函数失败："+QString::fromUtf8(e.what());}
    }
    if(out.applied && k==K::CockroachDb && before.exists && !remove)
        out.warning="此版本 CockroachDB 的触发器编辑使用自动提交的删除重建；失败时会尝试恢复原触发器。";
    if(out.applied && k==K::YugabyteDb && before.exists && !remove)
        out.warning="YugabyteDB 触发器编辑使用自动提交的删除重建；失败时会尝试恢复原触发器。";
    return out;
}
} // namespace quesail
