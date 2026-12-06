#include "navidog/informix.hpp"
#include "navidog/database.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/sql.hpp"
#include "jdbc_catalog.hpp"
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QRegularExpression>
#include <stdexcept>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
QueryResult read(Database& db, const QString& sql, QVector<QVariant> args, const Cancellation& cancel,
                 QueryLimits limits = {10000, 8 * 1024 * 1024, 4096}) {
    auto out = args.isEmpty() ? db.execute(sql, limits, cancel) : db.executeBound(sql, args, limits, cancel);
    if (out.cancelled || cancel->load()) fail("Informix 目录操作已停止");
    if (!out.error.isEmpty()) fail(out.error);
    if (out.truncated || out.cellTruncated) fail("Informix 目录读取不完整");
    return out;
}
QString name(const QVector<QVariant>& row, qsizetype i) {
    return row.value(i).toString().trimmed();
}
}

ConnectionProfile informixObjectProfile(ConnectionProfile p, const CatalogNode& node) {
    if (!node.database.isEmpty()) p.database = node.database;
    p.advanced.initialSql.clear();
    auto& url = p.jdbcConnectionUrl;
    url = url.trimmed();
    // Structured SQL always delimits identifiers. Keep the configured query workspace URL intact.
    static const QRegularExpression setting(R"(([:;])DELIMIDENT=[^;]*)", QRegularExpression::CaseInsensitiveOption);
    const auto present = setting.match(url);
    if (present.hasMatch()) {
        url.replace(present.capturedStart(), present.capturedLength(), present.captured(1) + "DELIMIDENT=Y");
    } else {
        static const QRegularExpression attributes(R"(^jdbc:informix-sqli://(?:\[[^\]]+\]|[^:/]+):[0-9]+/[^:;]*:)", QRegularExpression::CaseInsensitiveOption);
        url += attributes.match(url).hasMatch() ? ";DELIMIDENT=Y" : ":DELIMIDENT=Y";
    }
    return p;
}

QString informixDatabase(Database& db, const Cancellation& cancel) {
    const auto result = read(db, "SELECT DBINFO('dbname') FROM systables WHERE tabid=1", {}, cancel);
    return name(result.rows.value(0), 0);
}
bool informixLoggedDatabase(Database& db, const QString& database, const Cancellation& cancel) {
    if (database.isEmpty() || informixDatabase(db, cancel) != database) return false;
    const auto result = read(db, "SELECT is_logging FROM sysmaster:sysdatabases WHERE name=?", {database}, cancel);
    return result.rows.size() == 1 && result.rows.front().value(0).toInt() == 1;
}

QString informixTableIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.schema.isEmpty() || node.object.isEmpty()) return {};
    const auto database = informixDatabase(db, cancel);
    if (database.isEmpty() || (!node.database.isEmpty() && node.database != database)) return {};
    const auto result = read(db,
        "SELECT tabid,version,partnum,created,flags FROM systables "
        "WHERE tabid>=100 AND owner=? AND tabname=? AND tabtype='T'",
        {node.schema, node.object}, cancel);
    if (result.rows.size() != 1) return {};
    const auto& row = result.rows.front();
    // RAW tables have no transaction logging even inside a logged database.
    if (!row.value(0).toUInt() || row.value(1).isNull() || row.value(4).isNull() ||
        (row.value(4).toInt() & 16)) return {};
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream << database << node.schema << node.object << row;
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool informixScalarColumn(const TableColumn& column) {
    const auto type = column.type.section('(', 0, 0).simplified().toUpper();
    static const QStringList scalar{"SMALLINT", "INT", "INTEGER", "INT8", "BIGINT", "SERIAL", "SERIAL8",
        "BIGSERIAL", "DEC", "DECIMAL", "NUMERIC", "MONEY", "FLOAT", "SMALLFLOAT", "DOUBLE PRECISION",
        "REAL", "CHAR", "CHARACTER", "NCHAR", "VARCHAR", "NVARCHAR", "LVARCHAR", "DATE", "BOOLEAN"};
    return scalar.contains(type) || type.startsWith("DATETIME YEAR TO ");
}

QString informixPageClause(qint64 offset, int limit) {
    if (offset < 0 || offset > 1000000000 || limit < 1 || limit > 1001) fail("Informix 分页范围无效");
    return (offset ? QString("SKIP %1 ").arg(offset) : QString{}) + QString("FIRST %1 ").arg(limit);
}

TableDefinition readInformixTable(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    auto target = node;
    const auto database = informixDatabase(db, cancel);
    if (database.isEmpty() || (!node.database.isEmpty() && database != node.database) || node.schema.isEmpty())
        fail("JDBC 会话未连接到所选 Informix 数据库，或目录缺少所有者。");
    target.database = database;
    const auto type = node.kind == "view" ? QString("V") : QString("T");
    const auto listed = read(db, "SELECT tabid FROM systables WHERE owner=? AND tabname=? AND tabtype=?",
        {node.schema, node.object, type}, cancel);
    if (listed.rows.size() != 1) fail("未能确认 Informix 表或视图身份");
    auto table = readJdbcTable(db, target, cancel, node.kind == "table", true);
    if (node.kind == "table") {
        table.node.key = informixTableIdentity(db, target, cancel);
        table.node.tableProperties["informixWritable"] = !table.node.key.isEmpty();
        for (auto& column : table.columns) {
            if (column.type.startsWith("SERIAL", Qt::CaseInsensitive) ||
                column.type.startsWith("BIGSERIAL", Qt::CaseInsensitive)) {
                column.autoIncrement = true;
                column.protectedReason = "Informix SERIAL 字段由数据库生成";
            }
        }
    }
    return table;
}

QString informixSourceTemplate(const ConnectionProfile& p, const CatalogNode& node) {
    const auto n = tableQualifiedName(p, node);
    if (node.kind=="view")
        return "CREATE VIEW " + n + " AS\nSELECT 1 AS id FROM systables WHERE tabid=1;";
    const auto owner = node.tableProperties.value("triggerTableOwner", node.schema).toString();
    const auto table = node.tableProperties.value("triggerTable", node.key).toString();
    const auto subject = quoteIdentifier(owner, p.driver) + "." +
        quoteIdentifier(table.isEmpty() ? QString("target_table") : table, p.driver);
    return "CREATE TRIGGER " + n + " INSERT ON " + subject +
        "\nREFERENCING NEW AS inserted_row\nFOR EACH ROW (EXECUTE PROCEDURE audit_insert());";
}

namespace {
QString sourceParts(Database& db, const QString& sql, QVector<QVariant> args, const Cancellation& cancel) {
    const auto result = read(db,sql,std::move(args),cancel,{20000,8*1024*1024,1024});
    QString text;
    int next = -1;
    for (const auto& row : result.rows) {
        const int sequence = row.value(0).toInt();
        if (next<0 && (sequence==0 || sequence==1)) next=sequence;
        if (next<0 || next++!=sequence) fail("Informix 源码分片不连续。");
        auto part = row.value(1).toString();
        while (part.endsWith(QChar(0))) part.chop(1);
        if (part.contains(QChar(0))) fail("Informix 源码含空字符。");
        text += part;
    }
    return text.trimmed();
}
void definitionCommand(Database& db, const QString& sql, const Cancellation& cancel) {
    const auto result = db.executeDefinition(sql,{1,8192,2048},cancel);
    if (result.cancelled || cancel->load()) fail("Informix 对象操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
}
void sourceTransaction(Database& db, TransactionAction action, const Cancellation& cancel) {
    const auto result = db.transaction(action,cancel);
    if (result.cancelled) fail("Informix 事务已停止。");
    if (!result.error.isEmpty()) fail(result.error);
}
}

SourceDefinition readInformixSource(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    SourceDefinition d;
    d.node=node;
    d.node.database=informixDatabase(db,cancel);
    if (d.node.database.isEmpty() || (!node.database.isEmpty() && d.node.database!=node.database) ||
        node.schema.isEmpty() || node.object.isEmpty())
        fail("无法确认 Informix 对象所在的数据库和所有者。");
    if (node.kind=="view") {
        const auto found = read(db,"SELECT tabid,version FROM systables WHERE owner=? AND tabname=? AND tabtype='V'",
                                {node.schema,node.object},cancel);
        if (found.rows.size()!=1) fail("未能确认 Informix 视图目录身份。");
        const auto& row=found.rows.front();
        d.node.key=name(row,0);
        d.creationContext["catalogVersion"]=name(row,1);
        d.sql=sourceParts(db,"SELECT seqno,viewtext FROM sysviews WHERE tabid=? ORDER BY seqno",{row[0]},cancel);
    } else {
        const auto found=read(db,"SELECT g.trigid,t.owner,t.tabname,t.tabid,s.state FROM systriggers g "
            "JOIN systables t ON t.tabid=g.tabid JOIN sysobjstate s ON s.tabid=t.tabid AND s.objtype='T' "
            "AND s.name=g.trigname AND s.owner=g.owner WHERE g.owner=? AND g.trigname=?",
            {node.schema,node.object},cancel);
        if (found.rows.size()!=1) fail("未能确认 Informix 触发器目录身份。");
        const auto& row=found.rows.front();
        d.node.key=name(row,0);
        d.node.tableProperties["triggerTableOwner"]=name(row,1);
        d.node.tableProperties["triggerTable"]=row.value(2).toString();
        d.creationContext["subjectId"]=name(row,3);
        d.creationContext["state"]=name(row,4);
        const auto header=sourceParts(db,"SELECT seqno,data FROM systrigbody WHERE trigid=? AND datakey='D' ORDER BY seqno",{row[0]},cancel);
        const auto body=sourceParts(db,"SELECT seqno,data FROM systrigbody WHERE trigid=? AND datakey='A' ORDER BY seqno",{row[0]},cancel);
        if (header.isEmpty()) fail("未能读取完整的 Informix 触发器声明。");
        d.sql=header+(body.isEmpty()?QString{}:"\n"+body);
    }
    if ((!node.key.isEmpty() && node.key!=d.node.key) || d.node.key.isEmpty() || d.sql.isEmpty())
        fail("Informix 对象已变化，请刷新目录后重试。");
    d.exists=true;
    return d;
}

SourceDesignResult applyInformixSource(const ConnectionProfile& p, const SourceDefinition& before,
                                      const CatalogNode& requested, const QString& input, bool remove,
                                      const Cancellation& cancel) {
    SourceDesignResult out;
    out.definition=before;
    std::unique_ptr<Database> db;
    bool transaction=false, committing=false;
    try {
        if (p.readOnly || p.http.enabled || (remove && !before.exists) ||
            requested.schema.isEmpty() || requested.object.isEmpty()) fail("请选择可写的 Informix 视图或触发器。");
        if (before.exists && (before.node.kind!=requested.kind || before.node.schema!=requested.schema ||
                              before.node.object!=requested.object)) fail("请通过原对象入口编辑。");
        auto node=requested;
        db=connectDatabase(informixObjectProfile(p,node));
        if (node.database.isEmpty()) node.database=informixDatabase(*db,cancel);
        if (!informixLoggedDatabase(*db,node.database,cancel)) fail("Informix 对象修改需要启用日志的数据库。");
        const auto user=read(*db,"SELECT USER FROM systables WHERE tabid=1",{},cancel);
        if (name(user.rows.value(0),0)!=node.schema) fail("请以对象所属用户连接后修改。");
        const auto view=node.kind=="view";
        QString statement;
        if (!remove) {
            const auto bytes=input.trimmed().toUtf8();
            if (bytes.size()>4*1024*1024 || bytes.contains('\0')) fail("Informix 对象定义长度或字符无效。");
            const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::Informix);
            QStringList header;
            int depth=0;
            bool ended=false;
            for (const auto& token : lexed.tokens) {
                if (token.kind==sql::TokenKind::Comment) continue;
                if (ended) fail("表单只执行一条对象创建语句。");
                const auto word=QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin)).toUpper();
                if (header.size()<2) header<<word;
                if (token.kind!=sql::TokenKind::Symbol) continue;
                if (word=="(") ++depth;
                if (word==")") --depth;
                if (!depth && word==";") ended=true;
                if (depth<0) fail("Informix 对象定义括号不匹配。");
            }
            if (!lexed.diagnostics.empty() || depth!=0 ||
                header!=QStringList{"CREATE",view?QString("VIEW"):QString("TRIGGER")}) fail("请输入单条 CREATE 定义。");
            statement=rewriteSourceTarget(QString::fromUtf8(bytes),p,node).trimmed();
            if (statement.endsWith(';')) statement.chop(1);
        }
        definitionCommand(*db,"SET LOCK MODE TO WAIT 5",cancel);
        definitionCommand(*db,"SET ISOLATION TO REPEATABLE READ",cancel);
        sourceTransaction(*db,TransactionAction::Begin,cancel);
        transaction=true;
        if (before.exists) {
            const auto fresh=readInformixSource(*db,before.node,cancel);
            if (fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)
                fail("Informix 对象定义或状态已变化，请重新读取。");
            if (view) {
                const auto id=fresh.node.key.toInt();
                const auto dependents=read(*db,"SELECT COUNT(*) FROM sysdepend WHERE btabid=?",{id},cancel);
                const auto grants=read(*db,"SELECT COUNT(*) FROM systabauth WHERE tabid=? AND grantee<>?",{id,node.schema},cancel);
                const auto columns=read(*db,"SELECT COUNT(*) FROM syscolauth WHERE tabid=? AND grantee<>?",{id,node.schema},cancel);
                const auto triggers=read(*db,"SELECT COUNT(*) FROM systriggers WHERE tabid=?",{id},cancel);
                if (dependents.rows.value(0).value(0).toInt() || triggers.rows.value(0).value(0).toInt() || (!remove &&
                    (grants.rows.value(0).value(0).toInt() || columns.rows.value(0).value(0).toInt())))
                    fail("此视图有依赖或需要保留的授权，请先处理后再修改。");
            } else if (!remove && !QStringList{"E","D"}.contains(fresh.creationContext.value("state").toString())) {
                fail("无法确认需要保留的触发器状态。");
            }
            definitionCommand(*db,sourceDropSql(p,fresh.node),cancel);
        }
        if (!remove) {
            definitionCommand(*db,statement,cancel);
            node.key.clear();
            out.definition=readInformixSource(*db,node,cancel);
            if (!view) {
                const auto& intended=before.exists ? before.node : requested;
                const auto table=intended.tableProperties.value("triggerTable", intended.key).toString();
                const auto owner=intended.tableProperties.value("triggerTableOwner", intended.schema).toString();
                if ((!table.isEmpty() && table!=out.definition.node.tableProperties.value("triggerTable").toString()) ||
                    (!owner.isEmpty() && owner!=out.definition.node.tableProperties.value("triggerTableOwner").toString()))
                    fail("触发器的目标表或所有者与目录选择不符。");
                if (before.exists && before.creationContext.value("state")=="D" && out.definition.creationContext.value("state")!="D") {
                    definitionCommand(*db,"SET TRIGGERS "+quoteIdentifier(node.object,p.driver)+" DISABLED",cancel);
                    out.definition=readInformixSource(*db,out.definition.node,cancel);
                    if (out.definition.creationContext.value("state")!="D") fail("未能保留触发器的禁用状态。");
                }
            }
        }
        committing=true;
        sourceTransaction(*db,TransactionAction::Commit,cancel);
        transaction=false;
        out.applied=true;
        out.deleted=remove;
        if (remove) out.definition={};
    } catch (const std::exception& e) {
        out.definition=before;
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(e.what());
        if (transaction) {
            try {sourceTransaction(*db,TransactionAction::Rollback,cancellation());out.rolledBack=!committing;}
            catch (...) {out.partial=true;}
            if (committing) out.partial=true;
        }
    }
    return out;
}

CatalogResult loadInformixObjects(Database& db, const ConnectionProfile&, const CatalogNode& parent,
                                  const Cancellation& cancel) {
    CatalogResult out;
    try {
        const auto database = informixDatabase(db, cancel);
        if (database.isEmpty() || (!parent.database.isEmpty() && parent.database != database))
            fail("JDBC 会话未连接到所选 Informix 数据库。");
        const auto add = [&](const QString& kind, const QString& label, const QString& object = {},
                             const QString& key = {}, bool expandable = true) -> CatalogNode& {
            auto child = parent;
            child.database = database;
            child.kind = kind;
            child.name = label;
            child.object = object;
            child.key = key;
            child.expandable = expandable;
            child.tableProperties.clear();
            out.nodes << child;
            return out.nodes.last();
        };
        if (parent.kind == "tables" || parent.kind == "views") {
            const bool table = parent.kind == "tables";
            const auto objects = read(db, "SELECT tabname,tabid FROM systables WHERE owner=? AND tabtype=? ORDER BY tabname",
                {parent.schema, table ? QString("T") : QString("V")}, cancel);
            for (const auto& row : objects.rows) {
                const auto label=row.value(0).toString();
                auto& object=add(table ? "table" : "view", label, label, name(row, 1));
                object.tableProperties["informixSystemObject"]=row.value(1).toInt()<100;
            }
        } else if (parent.kind == "table" || parent.kind == "view") {
            add("columns", "字段", parent.object);
            if (parent.kind == "table") add("triggers", "触发器", parent.object);
        } else if (parent.kind == "columns") {
            auto target = parent;
            const auto types = read(db, "SELECT tabtype FROM systables WHERE owner=? AND tabname=?",
                {parent.schema, parent.object}, cancel);
            if (types.rows.size() != 1) fail("未能确认 Informix 表或视图类型");
            target.kind = name(types.rows.front(), 0) == "V" ? "view" : "table";
            const auto definition = readInformixTable(db, target, cancel);
            for (const auto& field : definition.columns) {
                auto& child = add("column", field.name, parent.object, field.name, false);
                child.detail = field.type;
                child.comment = field.comment;
            }
        } else {
            const auto triggers = read(db, "SELECT g.trigname,g.trigid,g.owner,t.tabname,t.owner,g.event "
                "FROM systriggers g JOIN systables t ON g.tabid=t.tabid WHERE t.owner=? AND t.tabname=? "
                "ORDER BY g.trigname,g.owner", {parent.schema, parent.object}, cancel);
            for (const auto& row : triggers.rows) {
                const auto label=row.value(0).toString();
                auto& child = add("trigger", label, label, name(row, 1), false);
                child.schema = name(row, 2);
                child.tableProperties["triggerTable"] = row.value(3).toString();
                child.tableProperties["triggerTableOwner"] = name(row, 4);
                child.detail = name(row, 5);
            }
        }
    } catch (const std::exception& e) {
        out.cancelled = cancel->load();
        if (!out.cancelled) out.error = QString::fromUtf8(e.what());
    }
    return out;
}
}
