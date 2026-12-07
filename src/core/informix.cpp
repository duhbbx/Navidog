#include "quesail/informix.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include "jdbc_catalog.hpp"
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QRegularExpression>
#include <QUuid>
#include <stdexcept>

namespace quesail {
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

bool gbase8sOracleMode(const ConnectionProfile& p) {
    static const QRegularExpression setting(R"((?:[:;])SQLMODE=ORACLE(?:;|$))",QRegularExpression::CaseInsensitiveOption);
    return p.driver==DatabaseKind::GBase8s && setting.match(p.jdbcConnectionUrl.trimmed()).hasMatch();
}

ConnectionProfile informixObjectProfile(ConnectionProfile p, const CatalogNode& node, InformixSqlMode mode) {
    if (!node.database.isEmpty()) p.database = node.database;
    p.advanced.initialSql.clear();
    auto& url = p.jdbcConnectionUrl;
    url = url.trimmed();
    static const QRegularExpression endpoint(
        R"(\Ajdbc:(?:informix-sqli|gbasedbt-sqli|gbasedbt-direct):(?://(?:\[[^\]]+\]|[^:/;]+):[^:/;]+)?(?:/[^:;]*)?(?::|$))",
        QRegularExpression::CaseInsensitiveOption);
    if (!endpoint.match(url).hasMatch()) fail("结构化对象操作需要 Informix 或 GBase 8s JDBC URL。");
    const auto configure = [&](const QString& property, const QString& value) {
        const QRegularExpression setting("([:;])"+property+"=[^;]*",QRegularExpression::CaseInsensitiveOption);
        const auto present = setting.match(url);
        if (present.hasMatch()) {
            url.replace(present.capturedStart(),present.capturedLength(),present.captured(1)+property+"="+value);
        } else {
            const auto head = endpoint.match(url).captured();
            const auto separator = !head.endsWith(':') ? QString(":") :
                (head.size()==url.size() ? QString{} : QString(";"));
            url += separator+property+"="+value;
        }
    };
    // Dedicated structured workbench sessions leave the configured SQL editor mode intact.
    configure("DELIMIDENT","Y");
    if (p.driver==DatabaseKind::GBase8s && mode!=InformixSqlMode::Configured)
        configure("SQLMODE",mode==InformixSqlMode::Oracle?"ORACLE":"GBASE");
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

QString informixTableIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel, DatabaseKind driver) {
    if (driver==DatabaseKind::GBase8s &&
        (node.object.startsWith("mtab$_",Qt::CaseInsensitive) || node.object.startsWith("mlog$_",Qt::CaseInsensitive)))
        return {};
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

TableDefinition readInformixTable(Database& db, const CatalogNode& node, const Cancellation& cancel, DatabaseKind driver) {
    auto target = node;
    const auto database = informixDatabase(db, cancel);
    if (database.isEmpty() || (!node.database.isEmpty() && database != node.database) || node.schema.isEmpty())
        fail("JDBC 会话未连接到所选 Informix 数据库，或目录缺少所有者。");
    target.database = database;
    const auto type = isSourceRelation(node.kind) ? QString("V") : QString("T");
    const auto listed = read(db, "SELECT tabid FROM systables WHERE owner=? AND tabname=? AND tabtype=?",
        {node.schema, node.object, type}, cancel);
    if (listed.rows.size() != 1) fail("未能确认 Informix 表或视图身份");
    auto table = readJdbcTable(db, target, cancel, node.kind == "table", true);
    if (node.kind == "table") {
        table.node.key = informixTableIdentity(db, target, cancel, driver);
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

QString gbase8sMaterializedMarker() {
    return "EXISTS (SELECT 1 FROM sysviews v WHERE v.tabid=t.tabid AND "
        "v.seqno=(SELECT MIN(s.seqno) FROM sysviews s WHERE s.tabid=t.tabid) "
        "AND UPPER(TRIM(v.viewtext)) LIKE 'CREATE MATERIALIZED VIEW %')";
}

namespace {
struct SourceTokens {
    QByteArray bytes;
    QVector<sql::Token> tokens;
    SourceTokens(const QString& text, sql::Dialect dialect) : bytes(text.toUtf8()) {
        const auto result=sql::lex(bytes.toStdString(),dialect);
        if (!result.diagnostics.empty()) fail("GBase 8s 定义中存在不完整的 SQL。");
        for (const auto& token:result.tokens)
            if (token.kind!=sql::TokenKind::Comment) tokens<<token;
    }
    QString word(qsizetype index) const {
        if (index<0 || index>=tokens.size()) return {};
        const auto& t=tokens[index];
        return QString::fromUtf8(bytes.mid(t.begin,t.end-t.begin));
    }
    bool is(qsizetype index, const char* kw) const {
        return index>=0 && index<tokens.size() && tokens[index].kind==sql::TokenKind::Word &&
            word(index).compare(QString::fromLatin1(kw),Qt::CaseInsensitive)==0;
    }
    QString identifier(qsizetype index) const {
        if (index<0 || index>=tokens.size()) fail("缺少对象标识符。");
        const auto text=word(index);
        if (tokens[index].kind==sql::TokenKind::Identifier && text.startsWith('"'))
            return text.mid(1,text.size()-2).replace("\"\"","\"");
        if (tokens[index].kind!=sql::TokenKind::Word) fail("对象标识符无效。");
        return text;
    }
};
void checkTriggerBody(const SourceTokens& ts, qsizetype first, const QString& triggerName) {
    while (first<ts.tokens.size() && !ts.is(first,"DECLARE") && !ts.is(first,"BEGIN")) ++first;
    if (first==ts.tokens.size()) fail("触发器需要完整的 PL/SQL 块。");
    struct Block { QString kind, name; };
    QVector<Block> blocks{{"DECLARATION",triggerName}};
    for (qsizetype i=first; i<ts.tokens.size(); ++i) {
        if (blocks.last().kind=="DECLARATION" && (ts.is(i,"FUNCTION") || ts.is(i,"PROCEDURE"))) {
            qsizetype body=i+2;
            int parentheses=0;
            for (;body<ts.tokens.size();++body) {
                const auto text=ts.word(body);
                if (text=="(") ++parentheses;
                else if (text==")") --parentheses;
                if (!parentheses && (text==";" || ts.is(body,"AS") || ts.is(body,"IS"))) break;
            }
            if (ts.is(body,"AS") || ts.is(body,"IS"))
                blocks<<Block{"DECLARATION",ts.identifier(i+1)};
            i=body;
        } else if (ts.is(i,"DECLARE") && i!=first) {
            blocks<<Block{"DECLARATION",{}};
        } else if (ts.is(i,"BEGIN")) {
            if (blocks.last().kind=="DECLARATION") blocks.last().kind="BEGIN";
            else blocks<<Block{"BEGIN",{}};
        } else if (ts.is(i,"IF") || ts.is(i,"LOOP") || ts.is(i,"CASE")) {
            blocks<<Block{ts.word(i).toUpper(),{}};
        } else if (ts.is(i,"END")) {
            const auto closed=blocks.takeLast();
            if (closed.kind=="DECLARATION") fail("触发器声明缺少 BEGIN。");
            const auto suffix=ts.word(i+1).toUpper();
            if (ts.is(i+1,"IF") || ts.is(i+1,"LOOP") || ts.is(i+1,"CASE")) {
                if (suffix!=closed.kind) fail("触发器的 PL/SQL 块结束类型不匹配。");
                ++i;
            } else if (closed.kind=="IF" || closed.kind=="LOOP") {
                fail("触发器缺少 END IF 或 END LOOP。");
            } else if (!closed.name.isEmpty() && i+1<ts.tokens.size() && ts.word(i+1)!=";" &&
                (ts.tokens[i+1].kind==sql::TokenKind::Word || ts.tokens[i+1].kind==sql::TokenKind::Identifier) &&
                ts.identifier(i+1).compare(closed.name,Qt::CaseInsensitive)==0) {
                ++i;
            }
            if (blocks.isEmpty()) {
                if (ts.word(i+1)==";") ++i;
                if (i+1!=ts.tokens.size()) fail("触发器编辑器一次只保存一个定义。");
                return;
            }
        }
    }
    fail("触发器缺少完整的 END。");
}
}

bool gbase8sOracleTrigger(const QString& source) {
    const SourceTokens ts(source,sql::Dialect::Oracle);
    if (!ts.is(0,"CREATE")) return false;
    const qsizetype trigger=ts.is(1,"OR") && ts.is(2,"REPLACE")?3:1;
    if (!ts.is(trigger,"TRIGGER")) return false;
    const auto timing=trigger+(ts.word(trigger+2)=="."?4:2);
    return ts.is(timing,"BEFORE") || ts.is(timing,"AFTER") || ts.is(timing,"INSTEAD");
}

QString gbase8sOracleTriggerSql(const ConnectionProfile& p, const CatalogNode& node,
                                const QString& input, bool replace) {
    auto text=input.trimmed();
    if (text.endsWith("\n/")) text.chop(2);
    const SourceTokens ts(text,sql::Dialect::Oracle);
    if (ts.bytes.size()>4*1024*1024 || ts.bytes.contains('\0') || !gbase8sOracleTrigger(text) ||
        sql::splitStatements(ts.bytes.toStdString(),sql::Dialect::Oracle).size()!=1)
        fail("请输入一条完整的 Oracle 模式 DML 触发器定义。");
    const qsizetype trigger=ts.is(1,"OR") ? 3 : 1;
    const qsizetype begin=trigger+1;
    const qsizetype end=ts.word(begin+1)=="."?begin+2:begin;
    const auto table=node.tableProperties.value("triggerTable",replace?QString{}:node.key).toString();
    const auto owner=node.tableProperties.value("triggerTableOwner",node.schema).toString();
    qsizetype on=end+1;
    while (on<ts.tokens.size() && !ts.is(on,"ON") && !ts.is(on,"BEGIN") && !ts.is(on,"DECLARE")) ++on;
    if (!ts.is(on,"ON") || owner.isEmpty() || table.isEmpty())
        fail("请选择触发器所属表或视图。");
    const bool qualified=ts.word(on+2)==".";
    const auto sourceOwner=qualified?ts.identifier(on+1):owner;
    const auto sourceTable=ts.identifier(on+(qualified?3:1));
    checkTriggerBody(ts,on+(qualified?4:2),ts.identifier(end));
    const auto matches=[&](const QString& original, const QString& wanted, qsizetype position) {
        return original.compare(wanted,ts.tokens[position].kind==sql::TokenKind::Identifier ?
            Qt::CaseSensitive : Qt::CaseInsensitive)==0;
    };
    if ((qualified && !matches(sourceOwner,owner,on+1)) ||
        !matches(sourceTable,table,on+(qualified?3:1))) fail("触发器的 ON 目标与选中的表或视图不一致。");
    auto bytes=ts.bytes;
    const auto objectStart=ts.tokens[begin].begin;
    bytes.replace(objectStart,ts.tokens[end].end-objectStart,tableQualifiedName(p,node).toUtf8());
    const auto opStart=ts.tokens[0].begin;
    const auto opEnd=ts.tokens[trigger-1].end;
    bytes.replace(opStart,opEnd-opStart,replace?"CREATE OR REPLACE":"CREATE");
    return QString::fromUtf8(bytes);
}

QString informixSourceTemplate(const ConnectionProfile& p, const CatalogNode& node) {
    const auto n = tableQualifiedName(p, node);
    if (node.kind=="materializedView")
        return "CREATE MATERIALIZED VIEW "+n+"\nBUILD IMMEDIATE REFRESH COMPLETE ON DEMAND\nAS SELECT id FROM source_table;";
    if (node.kind=="view")
        return "CREATE VIEW " + n + " AS\nSELECT 1 AS id FROM systables WHERE tabid=1;";
    const auto owner = node.tableProperties.value("triggerTableOwner", node.schema).toString();
    const auto table = node.tableProperties.value("triggerTable", node.key).toString();
    const auto subject = quoteIdentifier(owner, p.driver) + "." +
        quoteIdentifier(table.isEmpty() ? QString("target_table") : table, p.driver);
    if (gbase8sOracleMode(p))
        return "CREATE TRIGGER "+n+"\nBEFORE INSERT ON "+subject+
            "\nFOR EACH ROW\nBEGIN\n    NULL;\nEND;";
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
    if (isSourceRelation(node.kind)) {
        const auto found = read(db,"SELECT tabid,version FROM systables WHERE owner=? AND tabname=? AND tabtype='V'",
                                {node.schema,node.object},cancel);
        if (found.rows.size()!=1) fail("未能确认 Informix 视图目录身份。");
        const auto& row=found.rows.front();
        d.node.key=name(row,0);
        d.creationContext["catalogVersion"]=name(row,1);
        d.sql=sourceParts(db,"SELECT seqno,viewtext FROM sysviews WHERE tabid=? ORDER BY seqno",{row[0]},cancel);
        static const QRegularExpression materialized(R"(\ACREATE\s+MATERIALIZED\s+VIEW(?:\s|$))",QRegularExpression::CaseInsensitiveOption);
        if (materialized.match(d.sql).hasMatch()!=(node.kind=="materializedView"))
            fail("目录中的视图类型已变化，请刷新目录。");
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

namespace {
QString gbaseRelationStatement(const ConnectionProfile& p, const CatalogNode& node, const QString& input,
                               bool replace) {
    const auto text=input.trimmed();
    const SourceTokens ts(text,sql::Dialect::Oracle);
    const bool mv=node.kind=="materializedView";
    qsizetype start=1;
    if (ts.is(1,"OR") && ts.is(2,"REPLACE")) start=3;
    if (!ts.is(0,"CREATE") || (mv && (start!=1 || !ts.is(start,"MATERIALIZED"))) ||
        !ts.is(start+(mv?1:0),"VIEW") || ts.bytes.size()>4*1024*1024 || ts.bytes.contains('\0'))
        fail("请输入完整的视图 CREATE 定义。");
    const auto spans=sql::splitStatements(ts.bytes.toStdString(),sql::Dialect::Oracle);
    if (spans.size()!=1) fail("视图设计一次只保存一条 CREATE 语句。");
    auto ddl=rewriteSourceTarget(text,p,node).trimmed();
    if (ddl.endsWith(';')) ddl.chop(1);
    const SourceTokens rewritten(ddl,sql::Dialect::Oracle);
    if (!mv) {
        const auto afterCreate=rewritten.tokens[start-1].end;
        ddl=QString::fromUtf8(rewritten.bytes.left(rewritten.tokens.front().begin)+
            (replace?"CREATE OR REPLACE":"CREATE")+rewritten.bytes.mid(afterCreate));
    }
    return ddl;
}
bool gbaseMaterializedIndependent(Database& db, const SourceDefinition& source, const Cancellation& cancel) {
    const auto& n=source.node;
    const auto id=n.key.toInt();
    if (id<100) return false;
    const auto dependencies=read(db,"SELECT COUNT(*) FROM sysdepend WHERE btabid=?",{id},cancel);
    const auto tableGrants=read(db,"SELECT COUNT(*) FROM systabauth WHERE tabid=? AND grantee<>?",{id,n.schema},cancel);
    const auto columnGrants=read(db,"SELECT COUNT(*) FROM syscolauth WHERE tabid=? AND grantee<>?",{id,n.schema},cancel);
    const auto jobs=read(db,"SELECT COUNT(*) FROM sysadmin:ph_task WHERE tk_dbs=? AND tk_name=?",
        {n.database,"Refresh_MV_"+n.object},cancel);
    for (const auto* result:{&dependencies,&tableGrants,&columnGrants,&jobs})
        if (result->rows.size()!=1 || result->rows.front().value(0).toInt()!=0) return false;
    return true;
}
void requireGbaseUnscheduledChange(const QString& sql) {
    const SourceTokens ts(sql,sql::Dialect::Oracle);
    int depth=0;
    for (qsizetype i=0;i<ts.tokens.size();++i) {
        const auto word=ts.word(i);
        if (word=="(") ++depth;
        else if (word==")") --depth;
        if (!depth && ts.is(i,"AS")) break;
        if (!depth && ((ts.is(i,"ON") && ts.is(i+1,"COMMIT")) ||
            (ts.is(i,"START") && ts.is(i+1,"WITH")) || ts.is(i,"NEXT")))
            fail("请通过原生 SQL 调整含有提交刷新或定时刷新的物化视图。");
    }
}
SourceDesignResult applyGbaseOracleSource(const ConnectionProfile& p, const SourceDefinition& before,
                                          const CatalogNode& requested, const QString& input, bool remove,
                                          const Cancellation& cancel) {
    SourceDesignResult out;
    out.definition=before;
    const auto mv=requested.kind=="materializedView";
    const auto trigger=requested.kind=="trigger";
    auto node=requested;
    auto staging=node;
    std::unique_ptr<Database> db;
    bool staged=false, removedOriginal=false, attempted=false;
    try {
        if (p.readOnly || p.http.enabled || (remove && !before.exists) ||
            node.schema.isEmpty() || node.object.isEmpty()) fail("请选择可写的 GBase 8s 对象。");
        if (before.exists && (before.node.kind!=node.kind || before.node.schema!=node.schema ||
                              before.node.object!=node.object || before.node.database!=node.database))
            fail("请通过原对象入口编辑 GBase 8s 定义。");
        auto target=informixObjectProfile(p,node,InformixSqlMode::Oracle);
        db=connectDatabase(target);
        const auto active=informixDatabase(*db,cancel);
        if (active.isEmpty() || (!node.database.isEmpty() && node.database!=active))
            fail("JDBC 会话未连接到所选 GBase 8s 数据库。");
        node.database=active;
        const auto user=read(*db,"SELECT USER FROM systables WHERE tabid=1",{},cancel);
        if (name(user.rows.value(0),0)!=node.schema) fail("请以对象所属用户连接后修改。");
        if (trigger && before.exists) {
            node.tableProperties["triggerTable"]=before.node.tableProperties.value("triggerTable");
            node.tableProperties["triggerTableOwner"]=before.node.tableProperties.value("triggerTableOwner");
        }
        const auto ddl=remove?QString{}:trigger?
            gbase8sOracleTriggerSql(p,node,input,before.exists):gbaseRelationStatement(p,node,input,before.exists);
        if (mv && before.exists && !remove) {
            requireGbaseUnscheduledChange(before.sql);
            requireGbaseUnscheduledChange(ddl);
            staging=node;
            staging.key.clear();
            staging.name=staging.object="ndg_mv_"+QUuid::createUuid().toString(QUuid::Id128);
            const auto validate=gbaseRelationStatement(p,staging,ddl,false);
            const auto snapshot=readInformixSource(*db,before.node,cancel);
            if (!gbaseMaterializedIndependent(*db,snapshot,cancel))
                fail("此物化视图存在依赖、直接授权或刷新任务。请先处理后再修改。");
            definitionCommand(*db,validate,cancel);
            staged=true;
            readInformixSource(*db,staging,cancel);
            definitionCommand(*db,sourceDropSql(p,staging),cancel);
            staged=false;
        }
        if (before.exists) {
            const auto fresh=readInformixSource(*db,before.node,cancel);
            if (fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)
                fail("对象定义已变化，请重新读取。");
            if (mv && !remove && !gbaseMaterializedIndependent(*db,fresh,cancel))
                fail("物化视图的依赖、授权或刷新任务已变化。");
            if (remove || mv) {
                attempted=true;
                definitionCommand(*db,sourceDropSql(p,fresh.node),cancel);
                removedOriginal=true;
            }
        }
        if (!remove) {
            attempted=true;
            definitionCommand(*db,ddl,cancel);
            node.key.clear();
            out.definition=readInformixSource(*db,node,cancel);
            if (trigger && before.exists && before.creationContext.value("state")=="D" &&
                out.definition.creationContext.value("state")!="D") {
                definitionCommand(*db,"ALTER TRIGGER "+tableQualifiedName(p,node)+" DISABLE",cancel);
                out.definition=readInformixSource(*db,out.definition.node,cancel);
                if (out.definition.creationContext.value("state")!="D") fail("未能保留触发器原有禁用状态。");
            }
        }
        out.applied=true;
        out.deleted=remove;
        if (remove) out.definition={};
    } catch (const std::exception& e) {
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(e.what());
        out.partial=attempted;
        if (staged && db) {
            try { definitionCommand(*db,sourceDropSql(p,staging),cancellation()); }
            catch (...) { out.warning="未能清理物化视图验证副本 "+staging.object;out.partial=true; }
        }
        if (mv && before.exists && removedOriginal && !remove && db) {
            try {
                const auto fresh=read(*db,"SELECT tabid FROM systables WHERE owner=? AND tabname=?",
                    {node.schema,node.object},cancellation());
                if (fresh.rows.isEmpty()) {
                    definitionCommand(*db,gbaseRelationStatement(p,node,before.sql,false),cancellation());
                    node.key.clear();
                    out.definition=readInformixSource(*db,node,cancellation());
                    out.restored=true;
                    out.warning+=(out.warning.isEmpty()?QString{}:QString("\n"))+
                        "已根据原定义重新生成物化视图，请刷新目录确认新对象身份。";
                }
            } catch (...) {
                out.warning+=(out.warning.isEmpty()?QString{}:QString("\n"))+"未能确认原物化视图已恢复。";
            }
        }
    }
    return out;
}
}

SourceDesignResult applyInformixSource(const ConnectionProfile& p, const SourceDefinition& before,
                                      const CatalogNode& requested, const QString& input, bool remove,
                                      const Cancellation& cancel) {
    if (p.driver==DatabaseKind::GBase8s && (requested.kind=="materializedView" ||
        (requested.kind=="view" && gbase8sOracleMode(p)) ||
        (requested.kind=="trigger" && (before.exists?gbase8sOracleTrigger(before.sql):gbase8sOracleMode(p)))))
        return applyGbaseOracleSource(p,before,requested,input,remove,cancel);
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

CatalogResult loadInformixObjects(Database& db, const ConnectionProfile& p, const CatalogNode& parent,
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
        if (parent.kind=="tables" || parent.kind=="views" || parent.kind=="materializedViews") {
            const bool table=parent.kind=="tables";
            const bool materialized=parent.kind=="materializedViews";
            QString predicate;
            if (p.driver==DatabaseKind::GBase8s)
                predicate=table ? " AND SUBSTR(LOWER(t.tabname),1,6) NOT IN ('mtab$_','mlog$_')" :
                    QString(materialized?" AND ":" AND NOT ")+gbase8sMaterializedMarker();
            const auto objects=read(db,"SELECT t.tabname,t.tabid FROM systables t WHERE t.owner=? AND t.tabtype=?"+
                predicate+" ORDER BY t.tabname",{parent.schema,table?QString("T"):QString("V")},cancel);
            for (const auto& row : objects.rows) {
                const auto label=row.value(0).toString();
                auto& object=add(table ? "table" : materialized ? "materializedView" : "view", label, label, name(row, 1));
                object.tableProperties["informixSystemObject"]=row.value(1).toInt()<100;
            }
        } else if (parent.kind == "table" || isSourceRelation(parent.kind)) {
            add("columns", "字段", parent.object);
            if (parent.kind=="table" || parent.kind=="view") add("triggers", "触发器", parent.object);
        } else if (parent.kind == "columns") {
            auto target = parent;
            const auto types = read(db, "SELECT tabtype FROM systables WHERE owner=? AND tabname=?",
                {parent.schema, parent.object}, cancel);
            if (types.rows.size() != 1) fail("未能确认 Informix 表或视图类型");
            target.kind = name(types.rows.front(), 0) == "V" ? "view" : "table";
            const auto definition = readInformixTable(db,target,cancel,p.driver);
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
