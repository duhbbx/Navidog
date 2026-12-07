#include "exasol_routines.hpp"
#include "quesail/database_tools.hpp"
#include "table_design_internal.hpp"

namespace quesail {
namespace {
constexpr auto kind=DatabaseKind::Exasol;
using design::fail;

QString q(const QString& name) {
    design::name(name);
    if (name.size()>128) fail("Exasol 标识符最多 128 个字符。");
    return quoteIdentifier(name,kind);
}

QString qualified(const CatalogNode& node) {
    if (node.kind!="function" || isSystemCatalogNode(kind,node)) fail("请选择 Exasol 用户 SQL 函数。");
    return q(node.schema)+"."+q(node.object);
}

QueryResult read(Database& db,const QString& sql,const Cancellation& cancel,const QVector<QVariant>& args={}) {
    const auto result=db.executeDefinition(sql,{10000,16*1024*1024,4*1024*1024},cancel,args);
    if (result.cancelled || cancel->load()) fail("Exasol 操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Exasol 目录或函数定义超过读取上限。");
    return result;
}

void checkedTransaction(Database& db,TransactionAction action,const Cancellation& cancel) {
    const auto result=db.transaction(action,cancel);
    if (result.cancelled || cancel->load()) fail("Exasol 事务已停止。");
    if (!result.error.isEmpty()) fail(result.error);
}

struct Header {
    QVector<CatalogNode> parameters;
    QString schema,name;
    int operationBegin=0,operationEnd=0,nameBegin=0,nameEnd=0,closingBegin=-1,closingEnd=-1;
};

QString parsedName(const design::Token& token) {
    if (token.kind!=sql::TokenKind::Word && token.kind!=sql::TokenKind::Identifier)
        fail("Exasol 函数或参数名称无效。");
    const auto name=token.kind==sql::TokenKind::Word?token.text.toUpper():design::unquote(token.text);
    q(name);
    return name;
}

QString argumentType(const QString& type) {
    static const QRegularExpression pattern(R"(\A[A-Za-z][A-Za-z0-9 ]*(?:\([0-9, ]+\))?(?: [A-Za-z ]+)?\z)");
    const auto simplified=type.simplified();
    if (!pattern.match(simplified).hasMatch()) fail("Exasol 参数类型无法用于调用："+type);
    return simplified;
}

Header header(const QString& statement) {
    if (statement.contains(QChar::Null) || statement.toUtf8().size()>4*1024*1024)
        fail("Exasol 函数定义无效或超过限制。");
    auto tokens=design::tokens(statement,kind);
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),tokens.end());
    const auto word=[&](int i) {
        const auto token=tokens.value(i);
        return token.kind==sql::TokenKind::Word?token.text.toUpper():QString{};
    };
    if (word(0)!="CREATE") fail("请输入完整的 Exasol CREATE FUNCTION 定义。");
    Header result;
    result.operationBegin=tokens.front().begin;
    int at=word(1)=="OR" && word(2)=="REPLACE"?3:1;
    result.operationEnd=tokens[at-1].end;
    if (word(at++)!="FUNCTION") fail("请输入 Exasol SQL FUNCTION 定义。");
    result.nameBegin=tokens.value(at).begin;
    result.name=parsedName(tokens.value(at++));
    if (tokens.value(at).text==".") {
        result.schema=result.name;
        result.name=parsedName(tokens.value(++at));
        ++at;
    }
    result.nameEnd=tokens[at-1].end;
    if (tokens.value(at++).text!="(") fail("Exasol 函数缺少参数列表。");
    while (at<tokens.size() && tokens[at].text!=")") {
        CatalogNode parameter;
        parameter.kind="parameter";
        parameter.name=parsedName(tokens.value(at++));
        const int first=at;
        int depth=0;
        for (;at<tokens.size();++at) {
            const auto& token=tokens[at].text;
            if (!depth && (token=="," || token==")")) break;
            if (token=="(") ++depth;
            if (token==")") --depth;
            if (token==";") fail("Exasol 函数参数类型无效。");
        }
        if (depth || first==at || at>=tokens.size()) fail("Exasol 函数参数类型不完整。");
        parameter.detail="IN "+design::slice(statement,tokens[first].begin,tokens[at-1].end);
        result.parameters<<parameter;
        if (tokens[at].text==",") {
            ++at;
            if (tokens.value(at).text==")") fail("Exasol 函数参数列表不完整。");
        }
    }
    if (tokens.value(at++).text!=")" || word(at++)!="RETURN")
        fail("Exasol 函数需要 RETURN 类型和 BEGIN 主体。");
    const int returnStart=at;
    while (at<tokens.size() && word(at)!="IS" && word(at)!="AS" && word(at)!="BEGIN") ++at;
    if (returnStart==at || at>=tokens.size()) fail("Exasol 函数返回类型不完整。");
    CatalogNode returned;
    returned.kind="parameter";
    returned.name="RETURN";
    returned.detail="RETURN "+design::slice(statement,tokens[returnStart].begin,tokens[at-1].end);
    result.parameters<<returned;
    auto end=tokens.size()-1;
    while (end>at && (tokens[end].text==";" || tokens[end].text=="/")) --end;
    if (word(end)!="END" && word(end-1)=="END") {
        if (parsedName(tokens[end])!=result.name) fail("Exasol 函数 END 后的名称必须与定义一致。");
        result.closingBegin=tokens[end].begin;
        result.closingEnd=tokens[end].end;
        --end;
    }
    if (end<=at || word(end)!="END") fail("Exasol 函数主体缺少最终 END。");
    return result;
}

void validate(const Header& source,const CatalogNode& node) {
    if (source.name!=node.object || (!source.schema.isEmpty() && source.schema!=node.schema))
        fail("Exasol 函数定义必须匹配当前 Schema 和对象名称。");
}

QString changeStatement(const QString& statement,const CatalogNode& node,bool replace) {
    const auto source=header(statement);
    validate(source,node);
    const auto text=statement.toStdString();
    const auto spans=sql::splitStatements(text,sql::Dialect::Exasol);
    if (spans.size()!=1 || !spans.front().compound) fail("一次只保存一条 Exasol 函数定义。");
    auto bytes=rewriteExasolFunction(statement,node).toUtf8();
    bytes.replace(source.operationBegin,source.operationEnd-source.operationBegin,replace?"CREATE OR REPLACE":"CREATE");
    auto sql=QString::fromUtf8(bytes).trimmed();
    if (sql.endsWith('/')) {
        sql.chop(1);
        sql=sql.trimmed();
    }
    return sql;
}

QVector<QVector<QVariant>> grants(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    return read(db,"SELECT grantee,privilege,grantor FROM EXA_ALL_OBJ_PRIVS "
        "WHERE object_schema=? AND object_name=? AND object_type='FUNCTION' ORDER BY 1,2,3",
        cancel,{node.schema,node.object}).rows;
}
}

CatalogResult loadExasolRoutines(Database& db,const CatalogNode& folder,const Cancellation& cancel) {
    CatalogResult result;
    if (folder.schema.isEmpty() || isSystemCatalogNode(kind,folder)) return result;
    if (folder.kind=="function") {
        auto node=folder;
        node.kind="parameters";
        node.name="参数";
        result.nodes<<node;
    } else if (folder.kind=="parameters") {
        auto node=folder;
        node.kind="function";
        result.nodes=readExasolFunction(db,node,cancel).parameters;
    } else if (folder.kind=="functions") {
        for (const auto& row:read(db,"SELECT function_name,function_object_id,function_comment FROM EXA_ALL_FUNCTIONS "
             "WHERE function_schema=? ORDER BY function_name",cancel,{folder.schema}).rows) {
            auto node=folder;
            node.kind="function";
            node.name=node.object=row.value(0).toString();
            node.key=row.value(1).toString();
            node.comment=row.value(2).toString();
            node.expandable=true;
            result.nodes<<node;
        }
    }
    return result;
}

QString exasolFunctionTemplate(const CatalogNode& node) {
    return "CREATE FUNCTION "+qualified(node)+"(p_value DECIMAL(18, 0))\n"
        "RETURN DECIMAL(18, 0)\nIS\nBEGIN\n    RETURN p_value;\nEND;";
}

QString exasolFunctionCall(const SourceDefinition& definition) {
    QStringList args;
    for (const auto& parameter:definition.parameters) {
        if (parameter.detail.startsWith("IN "))
            args<<"CAST(NULL AS "+argumentType(parameter.detail.mid(3))+")";
    }
    return "SELECT "+qualified(definition.node)+"("+args.join(", ")+");";
}

QString exasolFunctionDrop(const CatalogNode& node) { return "DROP FUNCTION "+qualified(node); }

QString rewriteExasolFunction(const QString& statement,const CatalogNode& node) {
    const auto source=header(statement);
    auto bytes=statement.toUtf8();
    if (source.closingBegin>=0)
        bytes.replace(source.closingBegin,source.closingEnd-source.closingBegin,q(node.object).toUtf8());
    bytes.replace(source.nameBegin,source.nameEnd-source.nameBegin,qualified(node).toUtf8());
    return QString::fromUtf8(bytes);
}

SourceDefinition readExasolFunction(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    qualified(node);
    const auto rows=read(db,"SELECT function_object_id,function_text,function_owner,function_comment FROM EXA_ALL_FUNCTIONS "
        "WHERE function_schema=? AND function_name=?",cancel,{node.schema,node.object});
    if (rows.rows.size()!=1 || rows.rows.front().value(0).toString().isEmpty())
        fail("无法唯一定位 Exasol 函数，请刷新目录。");
    const auto& row=rows.rows.front();
    SourceDefinition result;
    result.node=node;
    result.node.key=row.value(0).toString();
    if (!node.key.isEmpty() && node.key!=result.node.key)
        fail("Exasol 函数身份已变化，请刷新目录。");
    result.sql=row.value(1).toString().trimmed();
    const auto source=header(result.sql);
    validate(source,node);
    result.parameters=source.parameters;
    result.creationContext={{"owner",row.value(2).toString()},{"comment",row.value(3).toString()},{"language","SQL"}};
    result.exists=true;
    return result;
}

SourceDesignResult applyExasolFunction(const ConnectionProfile& profile,const SourceDefinition& before,const CatalogNode& node,
                                       const QString& statement,bool remove,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    std::unique_ptr<Database> db;
    bool transaction=false,committing=false;
    try {
        if (profile.readOnly || profile.http.enabled) fail("Exasol 函数需要可写的 JDBC 会话。");
        if (before.exists && (node.schema!=before.node.schema || node.object!=before.node.object))
            fail("请从原对象的定义页保存 Exasol 函数。");
        if (remove && !before.exists) fail("请从目录选择已有 Exasol 函数。");
        const auto ddl=remove?exasolFunctionDrop(before.node):changeStatement(statement,node,before.exists);
        auto connection=profile;
        connection.advanced.initialSql.clear();
        db=connectDatabase(connection);
        checkedTransaction(*db,TransactionAction::Begin,cancel);
        transaction=true;
        QVector<QVector<QVariant>> previousGrants;
        if (before.exists) {
            const auto fresh=readExasolFunction(*db,before.node,cancel);
            if (fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)
                fail("Exasol 函数已变化，请重新读取。");
            if (!remove) previousGrants=grants(*db,before.node,cancel);
        }
        read(*db,ddl,cancel);
        auto selected=node;
        selected.key.clear();
        auto after=before;
        if (!remove) {
            after=readExasolFunction(*db,selected,cancel);
            if (before.exists && before.creationContext.value("owner")!=after.creationContext.value("owner"))
                fail("替换会改变函数所有者，已撤销本次修改。");
            if (before.exists) {
                const auto currentGrants=grants(*db,after.node,cancel);
                if (currentGrants!=previousGrants) {
                    const auto current=read(*db,"SELECT CURRENT_USER",cancel).rows.value(0).value(0).toString();
                    for (const auto& entry:previousGrants) {
                        if (currentGrants.contains(entry)) continue;
                        if (current.isEmpty() || entry.value(1).toString()!="EXECUTE" ||
                            entry.value(2).toString().compare(current,Qt::CaseInsensitive)!=0)
                            fail("无法完整保留其他授权者授予的函数权限，已撤销替换。");
                        const auto grantee=entry.value(0).toString();
                        read(*db,"GRANT EXECUTE ON "+qualified(after.node)+" TO "+
                            (grantee.compare("PUBLIC",Qt::CaseInsensitive)==0?QString("PUBLIC"):q(grantee)),cancel);
                    }
                    if (grants(*db,after.node,cancel)!=previousGrants)
                        fail("无法确认函数授权完整保留，已撤销替换。");
                }
            }
            const auto comment=before.creationContext.value("comment").toString();
            if (before.exists && comment!=after.creationContext.value("comment").toString()) {
                read(*db,"COMMENT ON FUNCTION "+qualified(after.node)+" IS "+design::lit(comment,kind),cancel);
                after.creationContext["comment"]=comment;
            }
        }
        committing=true;
        checkedTransaction(*db,TransactionAction::Commit,cancel);
        transaction=false;
        result.definition=after;
        result.definition.exists=!remove;
        result.applied=true;
        result.deleted=remove;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        if (transaction) {
            try {
                checkedTransaction(*db,TransactionAction::Rollback,cancellation());
                result.rolledBack=true;
            } catch (...) { result.partial=committing; }
        }
    }
    return result;
}
}
