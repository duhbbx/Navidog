#include "vertica_routines.hpp"
#include "navidog/database_tools.hpp"
#include "table_design_internal.hpp"

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::Vertica;
using design::fail;

QString quoted(const QString& name) {
    design::name(name);
    if (name.toUtf8().size()>128) fail("Vertica 标识符不能超过 128 字节。");
    return quoteIdentifier(name,kind);
}

QString qualified(const CatalogNode& node) {
    if (!isRoutineObject(node.kind) || isSystemCatalogNode(kind,node)) fail("请选择用户 Schema 中的例程。");
    return quoted(node.schema)+"."+quoted(node.object);
}

struct Argument {
    QString name,type,mode;
    QString declaration(bool procedure) const {
        return (procedure ? mode+" " : QString{})+quoted(name)+" "+type;
    }
};

struct Header {
    QString schema,name,objectKind;
    QVector<Argument> arguments;
    int nameBegin=0,nameEnd=0,operationEnd=0,argumentsBegin=0,argumentsEnd=0;
};

QVector<design::Token> tokens(const QString& input) {
    auto result=design::tokens(input,kind);
    result.erase(std::remove_if(result.begin(),result.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),result.end());
    return result;
}

QString identifier(const design::Token& token) {
    if (token.kind!=sql::TokenKind::Identifier && token.kind!=sql::TokenKind::Word)
        fail("Vertica 例程标识符不完整。");
    auto value=design::unquote(token.text);
    quoted(value);
    return value;
}

QString parameterType(QString type) {
    type=type.simplified();
    static const QRegularExpression syntax(
        R"(\A[A-Za-z][A-Za-z0-9_]*(?: [A-Za-z][A-Za-z0-9_]*)*(?:\s*\(\s*[0-9]+\s*(?:,\s*[0-9]+\s*)?\))?(?: WITH(?:OUT)? TIME ZONE)?\z)",
        QRegularExpression::CaseInsensitiveOption);
    if (!syntax.match(type).hasMatch()) fail("Vertica 例程签名包含未识别的参数类型。");
    return type;
}

QVector<Argument> parseArguments(const QString& text,bool procedure) {
    const auto parts=tokens(text);
    QVector<Argument> result;
    int i=0;
    while (i<parts.size()) {
        const auto mode=parts[i].text.toUpper();
        Argument argument{{},{},"IN"};
        if (procedure && (mode=="IN" || mode=="OUT" || mode=="INOUT")) {
            argument.mode=mode;
            ++i;
        }
        argument.name=identifier(parts.value(i++));
        const auto begin=i;
        int depth=0;
        for (;i<parts.size();++i) {
            const auto& token=parts[i].text;
            if (!depth && token==",") break;
            if (token=="(") ++depth;
            if (token==")" && --depth<0) fail("Vertica 例程参数括号不匹配。");
        }
        if (depth || i==begin) fail("Vertica 例程参数缺少有效类型。");
        argument.type=parameterType(design::slice(text,parts[begin].begin,parts[i-1].end));
        result<<argument;
        if (i<parts.size() && ++i==parts.size()) fail("Vertica 例程参数列表不完整。");
    }
    return result;
}

QStringList inputTypes(const QVector<Argument>& arguments) {
    QStringList result;
    for (const auto& entry:arguments)
        if (entry.mode!="OUT") result<<entry.type;
    return result;
}

QStringList typeIdentity(QStringList types) {
    static const QMap<QString,QString> aliases{
        {"INT","INTEGER"},{"BIGINT","INTEGER"},{"SMALLINT","INTEGER"},{"TINYINT","INTEGER"},{"INT8","INTEGER"},
        {"BOOLEAN","BOOL"},{"DOUBLE","FLOAT"},{"DOUBLE PRECISION","FLOAT"},{"REAL","FLOAT"},{"FLOAT8","FLOAT"},
        {"DECIMAL","NUMERIC"},{"NUMBER","NUMERIC"},{"CHARACTER","CHAR"},{"CHARACTER VARYING","VARCHAR"},
        {"TIMESTAMP WITH TIME ZONE","TIMESTAMPTZ"},{"TIMESTAMP WITHOUT TIME ZONE","TIMESTAMP"}
    };
    for (auto& type:types) {
        const auto base=type.section('(',0,0).trimmed().toUpper();
        const auto parameters=type.indexOf('(');
        type=aliases.value(base,base)+(parameters<0 ? QString{} : type.mid(parameters).remove(' '));
    }
    return types;
}

Header header(const QString& input) {
    if (input.contains(QChar::Null) || input.toUtf8().size()>4*1024*1024)
        fail("Vertica 例程定义无效或超过 4 MiB。");
    const auto ts=tokens(input);
    const auto word=[&](int i) {return ts.value(i).kind==sql::TokenKind::Word ? ts.value(i).text.toUpper() : QString{};};
    if (word(0)!="CREATE") fail("请输入完整的 Vertica CREATE 定义。");
    int i=1;
    if (word(i)=="OR" && word(i+1)=="REPLACE") i+=2;
    Header result;
    result.operationEnd=ts[i-1].end;
    result.objectKind=word(i++).toLower();
    if (!isRoutineObject(result.objectKind)) fail("请输入 SQL 函数或 PL/vSQL 存储过程。");
    if (word(i)=="IF") fail("例程编辑器需要明确的新建或替换操作。");
    result.nameBegin=ts.value(i).begin;
    result.name=identifier(ts.value(i++));
    if (ts.value(i).text==".") {
        result.schema=result.name;
        result.name=identifier(ts.value(i+1));
        i+=2;
    }
    result.nameEnd=ts[i-1].end;
    if (ts.value(i).text!="(") fail("请填写 Schema、例程名称和参数括号。");
    result.argumentsBegin=ts[i++].end;
    for (int depth=1;i<ts.size();++i) {
        if (ts[i].text=="(") ++depth;
        if (ts[i].text==")" && --depth==0) {
            result.argumentsEnd=ts[i].begin;
            result.arguments=parseArguments(design::slice(input,result.argumentsBegin,result.argumentsEnd),
                                            result.objectKind=="procedure");
            return result;
        }
    }
    fail("Vertica 例程参数括号未闭合。");
}

bool matches(const Header& definition,const CatalogNode& node) {
    return definition.objectKind==node.kind && definition.name.compare(node.object,Qt::CaseInsensitive)==0 &&
        (definition.schema.isEmpty() || definition.schema.compare(node.schema,Qt::CaseInsensitive)==0);
}

QString key(const QString& declaration) { return "("+declaration+")"; }
QString argumentsFor(const CatalogNode& node) {
    if (!node.key.startsWith('(') || !node.key.endsWith(')')) fail("请从目录选择带参数签名的例程。");
    return node.key.mid(1,node.key.size()-2);
}

QueryResult read(Database& db,const QString& statement,const QVector<QVariant>& bindings,const Cancellation& cancel) {
    auto result=db.executeDefinition(statement,{10000,16*1024*1024,4*1024*1024},cancel,bindings);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Vertica 例程目录或定义超出完整读取上限。");
    return result;
}

CatalogNode folderNode(CatalogNode node) {
    node.kind=node.kind=="procedure" ? "procedures" : "functions";
    return node;
}

QVector<CatalogNode> routines(Database& db,const CatalogNode& folder,const Cancellation& cancel,bool named) {
    const bool procedure=folder.kind=="procedures";
    const QString object=procedure ? "procedure" : "function";
    auto query=procedure ?
        QString("SELECT procedure_name,procedure_arguments,owner,language,security FROM v_catalog.user_procedures"
                " WHERE schema_name=? AND LOWER(language) IN ('pl/vsql','plvsql','plpgsql','pl/pgsql')") :
        QString("SELECT function_name,function_argument_type,comment "
                "FROM v_catalog.user_functions WHERE schema_name=? AND COALESCE(function_definition,'')<>''");
    QVector<QVariant> bindings{folder.schema};
    if (named) {
        query+=" AND LOWER("+object+"_name)=LOWER(?)";
        bindings<<folder.object;
    }
    const auto rows=read(db,query+" ORDER BY 1,2",bindings,cancel);
    QVector<CatalogNode> result;
    for (const auto& row:rows.rows) {
        auto node=folder;
        node.kind=object;
        node.name=node.object=row.value(0).toString();
        node.detail=row.value(1).toString();
        node.key=key(node.detail);
        node.comment=procedure ? row.value(2).toString()+" · "+row.value(3).toString() : row.value(2).toString();
        node.expandable=true;
        node.tableProperties["routineKind"]=node.kind;
        result<<node;
    }
    return result;
}

QString exportedProcedure(Database& db,const CatalogNode& node,const QVector<Argument>& arguments,const Cancellation& cancel) {
    const auto object=qualified(node)+"("+inputTypes(arguments).join(", ")+")";
    const auto rows=read(db,"SELECT EXPORT_OBJECTS('', ?)",{object},cancel);
    if (rows.rows.size()!=1) fail("Vertica 未返回唯一的存储过程定义。");
    const auto script=rows.rows.front().value(0).toString().toUtf8().toStdString();
    QString result;
    for (const auto& span:sql::splitStatements(script,sql::Dialect::Vertica)) {
        const auto stmt=sql::statementSource(script,span,sql::Dialect::Vertica);
        auto text=QString::fromUtf8(stmt.data(),int(stmt.size())).trimmed();
        const auto ts=tokens(text);
        if (ts.value(0).text.compare("CREATE",Qt::CaseInsensitive)!=0 ||
            ts.value(1).text.compare("PROCEDURE",Qt::CaseInsensitive)!=0) continue;
        const auto found=header(text);
        if (!matches(found,node) || typeIdentity(inputTypes(found.arguments))!=typeIdentity(inputTypes(arguments))) continue;
        if (!result.isEmpty()) fail("Vertica 导出包含多个同签名的存储过程。");
        QStringList declarations;
        for (const auto& argument:arguments) declarations<<argument.declaration(true);
        auto bytes=text.toUtf8();
        bytes.replace(found.argumentsBegin,found.argumentsEnd-found.argumentsBegin,declarations.join(", ").toUtf8());
        result=QString::fromUtf8(bytes)+";";
    }
    if (result.isEmpty()) fail("Vertica 导出中找不到当前签名的存储过程。");
    return result;
}

QString definitionSql(const QString& text,const CatalogNode& node,const Header& parsed,bool replace) {
    if (sql::splitStatements(text.toUtf8().toStdString(),sql::Dialect::Vertica).size()!=1)
        fail("例程编辑器一次只保存一条 CREATE 定义。");
    const auto ts=tokens(text);
    const QString suffix=design::slice(text,parsed.argumentsEnd,ts.last().end);
    static const QRegularExpression sqlFunction(R"(\A\)\s+RETURN\b[\s\S]+?\bAS\s+BEGIN\s+RETURN\b[\s\S]+;\s*END\s*;?\z)",
                                                QRegularExpression::CaseInsensitiveOption);
    if (node.kind=="function" && !sqlFunction.match(suffix).hasMatch())
        fail("函数需要完整的 RETURN 类型和 AS BEGIN RETURN 表达式。");
    if (node.kind=="procedure") {
        const auto bodyIndex=ts.last().text==";" ? ts.size()-2 : ts.size()-1;
        if (ts.value(bodyIndex).kind!=sql::TokenKind::String ||
            ts.value(bodyIndex-1).text.compare("AS",Qt::CaseInsensitive)!=0)
            fail("存储过程需要完整的 AS 引用正文。");
        const auto options=design::slice(text,parsed.argumentsEnd,ts[bodyIndex-1].begin);
        static const QRegularExpression procedureOptions(
            R"(\A\)\s*(?:LANGUAGE\s+'?(?:PL/vSQL|PLvSQL|PLpgSQL)'?\s*)?(?:SECURITY\s+(?:DEFINER|INVOKER)\s*)?\z)",
            QRegularExpression::CaseInsensitiveOption);
        if (!procedureOptions.match(options).hasMatch()) fail("请选择 PL/vSQL 存储过程。");
    }
    auto bytes=text.toUtf8();
    bytes.replace(parsed.nameBegin,parsed.nameEnd-parsed.nameBegin,qualified(node).toUtf8());
    bytes.replace(ts.front().begin,parsed.operationEnd-ts.front().begin,replace?"CREATE OR REPLACE":"CREATE");
    return QString::fromUtf8(bytes).trimmed();
}
}

CatalogResult loadVerticaRoutines(Database& db,const ConnectionProfile&,const CatalogNode& folder,const Cancellation& cancel) {
    CatalogResult result;
    if (isSystemCatalogNode(kind,folder)) return result;
    if (isRoutineObject(folder.kind)) {
        auto node=folder;
        node.kind="parameters";
        node.name="参数";
        result.nodes<<node;
    } else if (folder.kind=="parameters") {
        const bool procedure=folder.tableProperties.value("routineKind").toString()=="procedure";
        for (const auto& argument:parseArguments(argumentsFor(folder),procedure)) {
            auto node=folder;
            node.kind="parameter";
            node.name=argument.name;
            node.detail=argument.mode+" "+argument.type;
            node.expandable=false;
            result.nodes<<node;
        }
    } else result.nodes=routines(db,folder,cancel,false);
    return result;
}

QString verticaRoutineTemplate(const CatalogNode& node) {
    return node.kind=="function"
        ? "CREATE FUNCTION "+qualified(node)+"(p_value INTEGER)\nRETURN INTEGER AS\nBEGIN\n    RETURN p_value;\nEND;"
        : "CREATE PROCEDURE "+qualified(node)+"(IN p_value INTEGER)\nLANGUAGE PLvSQL SECURITY INVOKER AS $$\n"
          "BEGIN\n    RAISE NOTICE 'value: %', p_value;\nEND;\n$$;";
}

QString rewriteVerticaRoutine(const QString& sql,const CatalogNode& node) {
    const auto parsed=header(sql);
    auto bytes=sql.toUtf8();
    bytes.replace(parsed.nameBegin,parsed.nameEnd-parsed.nameBegin,qualified(node).toUtf8());
    return QString::fromUtf8(bytes);
}

QString verticaRoutineDropSql(const CatalogNode& node) {
    const auto args=parseArguments(argumentsFor(node),node.kind=="procedure");
    return "DROP "+node.kind.toUpper()+" "+qualified(node)+"("+inputTypes(args).join(", ")+")";
}

QString verticaRoutineCallSql(const SourceDefinition& source) {
    const auto& node=source.node;
    QStringList placeholders;
    for (const auto& type:inputTypes(parseArguments(argumentsFor(node),node.kind=="procedure")))
        placeholders<<"CAST(NULL AS "+type+")";
    return QString(node.kind=="procedure"?"CALL ":"SELECT ")+qualified(node)+"("+placeholders.join(", ")+");";
}

SourceDefinition readVerticaRoutine(Database& db,const ConnectionProfile& profile,const CatalogNode& node,const Cancellation& cancel) {
    const auto signature=argumentsFor(node);
    const bool procedure=node.kind=="procedure";
    const auto arguments=parseArguments(signature,procedure);
    SourceDefinition result;
    result.node=node;
    result.exists=true;
    if (procedure) {
        const auto rows=read(db,"SELECT owner,language,security FROM v_catalog.user_procedures "
            "WHERE schema_name=? AND procedure_name=? AND COALESCE(procedure_arguments,'')=?",
            {node.schema,node.object,signature},cancel);
        if (rows.rows.size()!=1) fail("Vertica 存储过程签名已变化，请刷新目录。");
        const auto& row=rows.rows.front();
        result.creationContext={{"owner",row.value(0).toString()},{"language",row.value(1).toString()},
                                {"security",row.value(2).toString()}};
        result.sql=exportedProcedure(db,node,arguments,cancel);
    } else {
        const auto rows=read(db,"SELECT function_return_type,function_definition FROM v_catalog.user_functions "
            "WHERE schema_name=? AND function_name=? AND COALESCE(function_argument_type,'')=?",
            {node.schema,node.object,signature},cancel);
        if (rows.rows.size()!=1) fail("Vertica 函数签名已变化，请刷新目录。");
        auto body=rows.rows.front().value(1).toString().trimmed();
        if (!body.startsWith("RETURN ",Qt::CaseInsensitive)) fail("Vertica 未返回完整的 SQL 函数定义。");
        if (body.endsWith(';')) body.chop(1);
        QStringList declarations;
        for (const auto& argument:arguments) declarations<<argument.declaration(false);
        result.sql="CREATE FUNCTION "+qualified(node)+"("+declarations.join(", ")+")\nRETURN "+
            parameterType(rows.rows.front().value(0).toString())+" AS\nBEGIN\n    "+body+";\nEND;";
    }
    auto folder=node;
    folder.kind="parameters";
    folder.tableProperties["routineKind"]=node.kind;
    result.parameters=loadVerticaRoutines(db,profile,folder,cancel).nodes;
    return result;
}

SourceDesignResult applyVerticaRoutine(const ConnectionProfile& profile,const SourceDefinition& before,
                                      const CatalogNode& target,const QString& input,bool remove,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    bool attempted=false,executed=false;
    try {
        if (profile.readOnly || profile.http.enabled) fail("例程变更需要可写的直连或 SSH 会话。");
        if (remove && !before.exists) fail("请刷新并选择已有例程。");
        if (before.exists && (before.node.object!=target.object || before.node.kind!=target.kind ||
            before.node.schema!=target.schema || before.node.database!=target.database))
            fail("例程目标已变化，请重新读取。");
        const auto parsed=remove ? Header{} : header(input);
        if (!remove && !matches(parsed,target)) fail("例程定义必须匹配当前的名称、类型和 Schema。");
        if (before.exists && !remove && typeIdentity(inputTypes(parsed.arguments))!=
                typeIdentity(inputTypes(parseArguments(argumentsFor(before.node),before.node.kind=="procedure"))))
            fail("参数签名变化时请新建重载。");
        const auto ddl=remove ? verticaRoutineDropSql(before.node) : definitionSql(input,target,parsed,before.exists);
        auto scoped=profile;
        if (!target.database.isEmpty()) scoped.database=target.database;
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        if (before.exists) {
            const auto live=readVerticaRoutine(*db,scoped,before.node,cancel);
            if (live.sql!=before.sql || live.creationContext!=before.creationContext)
                fail("此例程已被其他会话修改，请重新读取。");
        }
        attempted=true;
        read(*db,ddl,{},cancel);
        executed=true;
        if (!remove) {
            const auto overloads=routines(*db,folderNode(target),cancel,true);
            const auto selected=std::find_if(overloads.cbegin(),overloads.cend(),[&](const auto& node) {
                return typeIdentity(inputTypes(parseArguments(node.detail,node.kind=="procedure")))==
                    typeIdentity(inputTypes(parsed.arguments));
            });
            if (selected==overloads.cend()) fail("例程已提交，刷新后可确认服务器返回的参数签名。");
            result.definition=readVerticaRoutine(*db,scoped,*selected,cancel);
        }
        result.applied=true;
        result.deleted=remove;
        result.definition.exists=!remove;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.partial=executed || (attempted && result.cancelled);
    }
    return result;
}
}
