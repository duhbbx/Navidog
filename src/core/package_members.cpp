#include "quesail/package_members.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/informix.hpp"
#include "quesail/routine_design.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sql.hpp"
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <stdexcept>
namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
QString lit(QString s){return "'"+s.replace("'","''")+"'";}
QString packageName(const CatalogNode& n){return n.tableProperties.value("packageName",n.object).toString();}
QueryResult run(Database& db,const QString& s,const Cancellation& c,int limit=1000,const QVector<QVariant>& args={}){
    if(c->load())fail("操作已停止");
    const QueryLimits limits{limit,4*1024*1024,1024*1024};
    auto r=args.isEmpty() ? db.executeDefinition(s,limits,c) : db.executeBound(s,args,limits,c);
    if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("包成员或参数超过完整读取上限");return r;
}
QString db2PublicMemberSql(const CatalogNode& package) {
    return "SELECT r.ROUTINENAME,r.SPECIFICNAME,r.ROUTINETYPE,r.ROUTINEID,m.MODULEID,"
        "r.FUNCTIONTYPE,r.PARM_COUNT,r.MODULEROUTINEIMPLEMENTED "
        "FROM SYSCAT.ROUTINES r JOIN SYSCAT.MODULES m ON r.ROUTINEMODULEID=m.MODULEID "
        "WHERE m.MODULETYPE='P' AND m.MODULESCHEMA=" + lit(package.schema) +
        " AND m.MODULENAME=" + lit(packageName(package)) +
        " AND r.ROUTINETYPE IN ('F','P') AND r.PUBLISHED='Y'";
}

CatalogResult db2PackageMembers(Database& db, const CatalogNode& package, const Cancellation& cancel) {
    const auto rows = run(db,db2PublicMemberSql(package) + " ORDER BY r.ROUTINENAME,r.SPECIFICNAME",cancel,4096);
    CatalogResult result;
    for (const auto& row : rows.rows) {
        auto member = package;
        member.name = member.object = row.value(0).toString();
        member.key = row.value(1).toString();
        member.kind = row.value(2).toString() == "F" ? "function" : "procedure";
        member.tableProperties["packageName"] = packageName(package);
        member.tableProperties["routineKind"] = member.kind;
        member.tableProperties["db2RoutineId"] = row.value(3);
        member.tableProperties["db2ModuleId"] = row.value(4);
        member.detail = member.key;
        member.expandable = true;
        result.nodes << member;
    }
    return result;
}

SourceDefinition readDb2PackageMember(Database& db, const ConnectionProfile& profile, const CatalogNode& member,
                                      const Cancellation& cancel) {
    if (member.schema.isEmpty() || packageName(member).isEmpty() || member.key.isEmpty()) fail("请选择具体的 Db2 包成员。");
    const auto rows = run(db,db2PublicMemberSql(member) + " AND r.ROUTINENAME=" + lit(member.object) +
        " AND r.SPECIFICNAME=" + lit(member.key) + " AND r.ROUTINETYPE=" +
        lit(member.kind == "function" ? "F" : "P"),cancel,2);
    if (rows.rows.size() != 1) fail("Db2 公开包成员已变化，请刷新目录。");
    const auto& row = rows.rows.front();
    if ((member.tableProperties.contains("db2RoutineId") &&
         row.value(3) != member.tableProperties.value("db2RoutineId")) ||
        (member.tableProperties.contains("db2ModuleId") &&
         row.value(4) != member.tableProperties.value("db2ModuleId")))
        fail("Db2 包或成员已被替换，请刷新目录。");
    SourceDefinition definition;
    try {
        definition = readPackageDefinition(db,profile,packageMemberBody(member),cancel);
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        auto spec = packageMemberBody(member);
        spec.kind = "packageSpec";
        definition = readPackageDefinition(db,profile,spec,cancel);
        definition.creationContext["readOnlyDefinition"] = true;
        definition.creationContext["readOnlyReason"] = "包体不可见，当前显示包规范和公开成员签名。";
    }
    definition.node = member;
    definition.parameters = readDb2RoutineParameters(db,member,cancel);
    definition.creationContext["db2RoutineId"] = QJsonValue::fromVariant(row.value(3));
    definition.creationContext["db2ModuleId"] = QJsonValue::fromVariant(row.value(4));
    definition.creationContext["db2FunctionType"] = row.value(5).toString().trimmed();
    definition.creationContext["db2ParameterCount"] = row.value(6).toInt();
    definition.creationContext["db2MemberUnimplemented"] = row.value(7).toString() == "N";
    return definition;
}
QString specHash(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    auto spec=n;spec.kind="packageSpec";spec.object=spec.name=packageName(n);spec.key.clear();
    const auto source=readPackageDefinition(db,p,spec,c);
    return QString::fromLatin1(QCryptographicHash::hash(source.sql.toUtf8(),QCryptographicHash::Sha256).toHex());
}
QString oracleType(const QVector<QVariant>& row){
    const auto owner=row.value(4).toString(),type=row.value(5).toString(),sub=row.value(6).toString();
    if(!type.isEmpty())return (owner.isEmpty()?QString{}:quoteIdentifier(owner,K::Oracle)+".")+quoteIdentifier(type,K::Oracle)+(sub.isEmpty()?QString{}:"."+quoteIdentifier(sub,K::Oracle));
    return row.value(3).toString();
}
QVector<CatalogNode> oracleParameters(Database& db,const CatalogNode& n,const Cancellation& c){
    if(n.key.isEmpty())fail("缺少包成员的精确 SUBPROGRAM_ID，请刷新目录");
    const auto identity=run(db,"SELECT subprogram_id FROM all_procedures WHERE owner="+lit(n.schema)+" AND object_name="+lit(packageName(n))+" AND procedure_name="+lit(n.object)+" AND subprogram_id="+lit(n.key),c,2);
    if(identity.rows.size()!=1)fail("包成员身份已变化，请刷新目录");
    const auto r=run(db,"SELECT argument_name,in_out,position,data_type,type_owner,type_name,type_subname,defaulted FROM all_arguments WHERE owner="+lit(n.schema)+" AND package_name="+lit(packageName(n))+" AND object_name="+lit(n.object)+" AND subprogram_id="+lit(n.key)+" AND data_level=0 ORDER BY sequence",c);
    QVector<CatalogNode> args;bool function=false;
    for(const auto& row:r.rows){auto a=n;a.kind="parameter";a.name=row[2].toInt()==0?"RETURN":row[0].toString();a.detail=(row[2].toInt()==0?QString("RETURN"):row[1].toString())+" "+oracleType(row);a.tableProperties["defaulted"]=row.value(7).toString()=="Y";a.expandable=false;args<<a;function|=row[2].toInt()==0;}
    if(function!=(n.kind=="function"))fail("包成员类型已变化，请刷新目录");return args;
}
QVector<CatalogNode> damengParameters(Database& db, const CatalogNode& member, const Cancellation& cancel) {
    bool valid = false;
    const auto id = member.key.toInt(&valid);
    if (!valid || id < 1) fail("达梦包成员缺少签名标识，请刷新目录。");
    const auto key = QString::number(id);
    const auto scope = " p.OWNER=" + lit(member.schema) + " AND p.OBJECT_NAME=" + lit(packageName(member)) +
        " AND p.PROCEDURE_NAME=" + lit(member.object) + " AND p.SUBPROGRAM_ID=" + key + " AND p.IS_PRIV=1";
    const auto identity = run(db, "SELECT p.OBJECT_ID FROM SYS.V$PKGPROCINFOS p WHERE" + scope, cancel, 2);
    const auto expectedObject = member.tableProperties.value("packageObjectId").toString();
    if (identity.rows.size() != 1 || (!expectedObject.isEmpty() &&
        identity.rows.front().value(0).toString() != expectedObject))
        fail("达梦包成员身份或权限已变化，请刷新目录。");
    const auto rows = run(db, "SELECT a.NAME,a.IOFLAG,a.TYPE$,a.PARAMID,a.DEFVAL FROM SYS.V$PKGPROCPARAMS a "
        "JOIN SYS.V$PKGPROCINFOS p ON p.OBJECT_ID=a.PKGID AND p.SUBPROGRAM_ID=a.MTDID+1 WHERE" +
        scope + " ORDER BY a.PARAMID", cancel, 256);
    QVector<CatalogNode> result;
    bool function = false;
    for (const auto& row : rows.rows) {
        const auto mode = row.value(1).toString().trimmed();
        const auto position = row.value(3).toInt();
        const auto returns = mode == "R" && position == 0;
        if (!(returns || (position > 0 && QStringList{"I","O","IO"}.contains(mode))))
            fail("达梦包成员含无法识别的参数模式。");
        auto arg = member;
        arg.kind = "parameter";
        arg.name = returns ? QString("RETURN") : row.value(0).toString();
        arg.detail = (returns ? QString("RETURN") : mode == "I" ? QString("IN") :
            mode == "O" ? QString("OUT") : QString("IN/OUT")) + " " + row.value(2).toString();
        arg.tableProperties["defaulted"] = !returns && !row.value(4).isNull() && !row.value(4).toString().isEmpty();
        arg.expandable = false;
        result << arg;
        function |= returns;
    }
    if (function != (member.kind == "function")) fail("达梦包成员签名已变化。");
    return result;
}

CatalogResult damengMembers(Database& db, const CatalogNode& package, const Cancellation& cancel) {
    const auto rows = run(db, "SELECT p.PROCEDURE_NAME,p.SUBPROGRAM_ID,p.OBJECT_ID,"
        "a.NAME,a.IOFLAG,a.TYPE$,a.PARAMID FROM SYS.V$PKGPROCINFOS p "
        "LEFT JOIN SYS.V$PKGPROCPARAMS a ON a.PKGID=p.OBJECT_ID AND a.MTDID+1=p.SUBPROGRAM_ID "
        "WHERE p.OWNER=" + lit(package.schema) + " AND p.OBJECT_NAME=" + lit(package.object) +
        " AND p.IS_PRIV=1 ORDER BY p.PROCEDURE_NAME,p.SUBPROGRAM_ID,a.PARAMID", cancel, 10000);
    CatalogResult result;
    QSet<QString> seen;
    for (const auto& row : rows.rows) {
        const auto key = row.value(1).toString();
        if (key.isEmpty()) fail("达梦包目录缺少方法标识。");
        if (!seen.contains(key)) {
            seen << key;
            auto member = package;
            member.name = member.object = row.value(0).toString();
            member.key = key;
            member.tableProperties["packageName"] = package.object;
            member.tableProperties["packageObjectId"] = row.value(2);
            member.kind = "procedure";
            member.detail.clear();
            member.expandable = true;
            result.nodes << member;
        }
        auto& member = result.nodes.last();
        const auto mode = row.value(4).toString().trimmed();
        if (mode == "R") member.kind = "function";
        if (mode == "I" || mode == "IO") {
            if (!member.detail.isEmpty()) member.detail += ", ";
            member.detail += row.value(5).toString();
        }
    }
    return result;
}

struct PublicPackageMember {
    CatalogNode node;
    QVector<CatalogNode> parameters;
};

QVector<PublicPackageMember> publicPackageMembers(const SourceDefinition& specification, K driver) {
    const auto source = specification.sql.toUtf8();
    const bool maria = driver == K::MariaDB;
    const auto modes = specification.sqlMode.split(',');
    const bool ansiQuotes = modes.contains("ORACLE") || modes.contains("ANSI_QUOTES");
    auto lexed = sql::lex(source.toStdString(), maria ? sql::Dialect::MySQL : driver == K::HighGo ? sql::Dialect::PostgreSQL : sql::Dialect::Oracle);
    if (!lexed.diagnostics.empty()) fail("无法完整解析包规范。");
    auto& tokens = lexed.tokens;
    tokens.erase(std::remove_if(tokens.begin(), tokens.end(), [](const auto& token) {
        return token.kind == sql::TokenKind::Comment;
    }), tokens.end());
    const int count = int(tokens.size());
    const auto word = [&](int index) {
        const auto& token = tokens.at(index);
        return QString::fromUtf8(source.mid(token.begin, token.end-token.begin));
    };
    const auto kw = [&](int index) {
        return index >= 0 && index < count && tokens[index].kind == sql::TokenKind::Word ?
            word(index).toUpper() : QString{};
    };
    const auto name = [&](int index) {
        if (index >= count) fail("公开包成员名称缺失。");
        const auto token = word(index);
        if (tokens[index].kind == sql::TokenKind::Word)
            return maria ? token : (driver==K::PolarDbPostgres || driver==K::HighGo) ? token.toLower() : token.toUpper();
        if (tokens[index].kind != sql::TokenKind::Identifier && !(maria && ansiQuotes && token.startsWith('"')))
            fail("公开包成员名称无效。");
        if (driver==K::HighGo && token.startsWith("U&\"",Qt::CaseInsensitive))
            return decodeIvorySqlIdentifier(token);
        const auto quote = token.front();
        return token.mid(1,token.size()-2).replace(QString(2,quote),QString(quote));
    };
    const auto text = [&](int begin, int end) {
        if (begin >= end) fail("公开包成员的参数类型缺失。");
        QStringList parts;
        for (int i = begin; i < end; ++i) parts << word(i);
        auto result=parts.join(' ');
        if (driver==K::PolarDbPostgres) result.replace(" . ",".").replace(" [ ]","[]");
        return result;
    };
    // These databases expose the whole package definition without a stable
    // catalog entry for each public member.
    int declaration = 0;
    while (declaration < count && kw(declaration) != "PACKAGE") ++declaration;
    if (declaration == count) fail("未找到包规范的声明区。");
    ++declaration;
    if (kw(declaration) == "IF" && kw(declaration+1) == "NOT" && kw(declaration+2) == "EXISTS")
        declaration += 3;
    name(declaration++);
    if (declaration < count && word(declaration) == ".") {
        ++declaration;
        name(declaration++);
    }
    while (declaration < count && kw(declaration) != "IS" && kw(declaration) != "AS" &&
           !(maria && QStringList{"FUNCTION","PROCEDURE","END"}.contains(kw(declaration))))
        ++declaration;
    if (declaration == count) fail("未找到包规范的声明区。");
    if (kw(declaration) == "IS" || kw(declaration) == "AS") ++declaration;
    QVector<PublicPackageMember> members;
    const auto parameter = [&](const CatalogNode& member, int begin, int end) {
        auto result = member;
        result.kind = "parameter";
        result.expandable = false;
        QString mode = "IN";
        const auto readMode = [&] {
            if (kw(begin) == "IN") {
                if (kw(++begin) == "OUT") { mode = "IN OUT"; ++begin; }
            } else if (kw(begin) == "OUT" || kw(begin) == "INOUT") {
                mode = kw(begin++);
            }
        };
        const bool leadingMode = maria && QStringList{"IN","OUT","INOUT"}.contains(kw(begin));
        if (leadingMode) readMode();
        result.name = name(begin++);
        if (!leadingMode) readMode();
        if (kw(begin) == "NOCOPY") ++begin;
        int limit = begin;
        while (limit < end && kw(limit) != "DEFAULT" && word(limit) != ":=" && word(limit) != ":")
            ++limit;
        result.detail = mode + " " + text(begin, limit);
        result.tableProperties["defaulted"] = limit < end && mode == "IN";
        return result;
    };
    while (declaration < count) {
        if (kw(declaration) == "END") break;
        int end = declaration, depth = 0;
        while (end < count) {
            const auto symbol = word(end);
            if (tokens[end].kind == sql::TokenKind::Symbol) {
                if (symbol == "(") ++depth;
                else if (symbol == ")" && --depth < 0) fail("公开包成员的参数括号不成对。");
                if (symbol == ";" && depth == 0) break;
            }
            ++end;
        }
        const auto type = kw(declaration);
        if (end == count) fail("包规范声明缺少结束符。");
        if (type == "PROCEDURE" || type == "FUNCTION") {
            if (members.size() >= 1000) fail("公开包成员数量超过读取上限。");
            auto member = specification.node;
            member.kind = type.toLower();
            member.tableProperties["packageName"] = specification.node.object;
            member.tableProperties["routineKind"] = member.kind;
            member.object = member.name = name(declaration+1);
            if (driver==K::GBase8s && tokens[declaration+1].kind==sql::TokenKind::Word)
                member.tableProperties["gbase8sBareMember"]=word(declaration+1);
            member.expandable = true;
            QVector<CatalogNode> args;
            auto cursor = declaration + 2;
            if (cursor < end && word(cursor) == "(") {
                int start = ++cursor;
                int nested = 0;
                for (; cursor < end; ++cursor) {
                    if (tokens[cursor].kind != sql::TokenKind::Symbol) continue;
                    const auto symbol = word(cursor);
                    if (symbol == ")" && nested == 0) break;
                    if (symbol == "(") ++nested;
                    if (symbol == ")") --nested;
                    if (symbol == "," && nested == 0) {
                        args << parameter(member, start, cursor);
                        start = cursor + 1;
                    }
                }
                if (cursor == end) fail("公开包成员签名缺少结束括号。");
                if (start != cursor) args << parameter(member, start, cursor);
                ++cursor;
            }
            if (type == "FUNCTION") {
                if (kw(cursor) != "RETURN" && !(maria && kw(cursor) == "RETURNS"))
                    fail("公开包函数缺少返回类型。");
                const auto begin = ++cursor;
                while (cursor < end && !QStringList{"DETERMINISTIC","PIPELINED","RESULT_CACHE","PARALLEL_ENABLE",
                    "AUTHID","ACCESSIBLE","AGGREGATE","COMMENT","LANGUAGE","SQL","CONTAINS","NO",
                    "READS","MODIFIES","STRICT","LEAKPROOF","PARALLEL","COST","ROWS","SET"}.contains(kw(cursor))) ++cursor;
                auto result = member;
                result.kind = "parameter";
                result.name = "RETURN";
                result.detail = "RETURN " + text(begin, cursor);
                result.expandable = false;
                args.prepend(result);
            }
            QStringList signature{member.kind, member.name};
            QStringList inputs;
            for (const auto& arg : args) {
                signature << arg.name << arg.detail << (arg.tableProperties.value("defaulted").toBool() ? "default" : "");
                if (arg.detail.startsWith("IN ") || arg.detail.startsWith("INOUT ")) inputs << arg.detail;
            }
            member.key = QString::fromLatin1(QCryptographicHash::hash(signature.join(QChar(0)).toUtf8(),
                                                                        QCryptographicHash::Sha256).toHex());
            member.detail = inputs.join(", ");
            for (auto& arg : args) arg.key = member.key;
            members << PublicPackageMember{member, args};
        }
        declaration = end + 1;
    }
    return members;
}
SourceDefinition publicPackageSpecification(Database& db, const ConnectionProfile& profile,
                                           const CatalogNode& node, const Cancellation& cancel) {
    auto scope = node;
    scope.kind = "packageSpec";
    scope.object = scope.name = packageName(node);
    scope.key.clear();
    return readPackageDefinition(db, profile, scope, cancel);
}

void readPackageMemberCallTypes(Database& db, K driver, SourceDefinition& definition, bool overloaded,
                      const Cancellation& cancel) {
    definition.creationContext["pgCallOverloaded"]=overloaded;
    definition.creationContext["pgCallDriver"]=int(driver);
    const PostgresCatalogNames names(driver);
    for (auto& argument:definition.parameters) {
        if (argument.detail.startsWith("RETURN ")) {
            argument.tableProperties["pgArgMode"]="t";
            continue;
        }
        const auto mode=argument.detail.startsWith("IN OUT ") || argument.detail.startsWith("INOUT ") ? QString("b") :
            argument.detail.startsWith("OUT ") ? QString("o") : QString("i");
        const auto type=argument.detail.mid(argument.detail.startsWith("IN OUT ") ? 7 :
            argument.detail.startsWith("INOUT ") ? 6 : mode=="o" ? 4 : 3);
        const auto rows=run(db,
            "SELECT COALESCE(en.nspname,n.nspname),COALESCE(e.typname,t.typname),"
            "e.oid IS NOT NULL,t.typtype::text FROM "+names.object("type")+" t "
            "JOIN "+names.object("namespace")+" n ON n.oid=t.typnamespace "
            "LEFT JOIN "+names.object("type")+" e ON e.oid=t.typelem AND e.typarray=t.oid "
            "LEFT JOIN "+names.object("namespace")+" en ON en.oid=e.typnamespace "
            "WHERE t.oid="+names.builtin("to_regtype")+(usesPostgresJdbcBindings(driver) ? "(?)::oid" : "($1)::oid"),cancel,2,{type});
        const auto row=rows.rows.value(0);
        if (rows.rows.size()!=1 || row.value(0).toString().isEmpty() || row.value(1).toString().isEmpty())
            fail("无法确认包成员参数类型 "+type+"，请用原生 SQL 指定参数。");
        argument.tableProperties["pgArgMode"]=mode;
        argument.tableProperties["pgArgTypeSchema"]=row.value(0);
        argument.tableProperties["pgArgTypeName"]=row.value(1);
        argument.tableProperties["pgArgArray"]=row.value(2).toBool();
        argument.tableProperties["pgPseudoType"]=row.value(3).toString()=="p";
    }
}

void readPolarMemberCall(Database& db,const ConnectionProfile& profile,SourceDefinition& definition,
                         const Cancellation& cancel) {
    const auto& node=definition.node;
    const auto candidates=run(db,"SELECT p.oid::text,m.nspname,"
        "pg_catalog.to_jsonb(COALESCE(p.proallargtypes,p.proargtypes::oid[]))::text,"
        "COALESCE(pg_catalog.to_jsonb(p.proargmodes)::text,'[]'),"
        "COALESCE(pg_catalog.to_jsonb(p.proargnames)::text,'[]') "
        "FROM pg_catalog.pg_pkg k JOIN pg_catalog.pg_namespace n ON n.oid=k.pkgnamespace "
        "JOIN pg_catalog.pg_namespace m ON m.nsppkgns=k.oid JOIN pg_catalog.pg_proc p ON p.pronamespace=m.oid "
        "WHERE n.nspname=$1 AND k.pkgname=$2 AND p.proname=$3 AND p.prokind=$4::\"char\"",
        cancel,256,{node.schema,packageName(node),node.object,node.kind=="function"?"f":"p"});
    QStringList requestedModes,requestedNames,requestedTypes;
    for (const auto& argument:definition.parameters) {
        if (argument.detail.startsWith("RETURN ")) continue;
        const auto mode=argument.detail.startsWith("IN OUT ") || argument.detail.startsWith("INOUT ") ? QString("b") :
            argument.detail.startsWith("OUT ") ? QString("o") : QString("i");
        const auto type=argument.detail.mid(argument.detail.startsWith("IN OUT ") ? 7 :
            argument.detail.startsWith("INOUT ") ? 6 : mode=="o" ? 4 : 3);
        const auto resolution=db.executeBound("SELECT pg_catalog.to_regtype($1)::oid::text",
            {type},{1,8192,2048},cancel);
        if (resolution.cancelled || cancel->load()) fail("操作已停止");
        const auto oid=resolution.rows.value(0).value(0).toString();
        if (!resolution.error.isEmpty() || resolution.truncated || resolution.cellTruncated || !oid.toUInt())
            fail("无法确认包成员参数类型 "+type+"。请使用原生 SQL 调用此签名。");
        requestedTypes << oid;
        requestedModes << mode;
        requestedNames << argument.name;
    }
    QVector<QVector<QVariant>> matches;
    int sameTypes=0;
    const auto array=[](const QVariant& value) { return QJsonDocument::fromJson(value.toByteArray()).array(); };
    for (const auto& row:candidates.rows) {
        QStringList types;
        for (const auto& oid:array(row.value(2))) types << oid.toVariant().toString();
        if (types!=requestedTypes) continue;
        const auto modes=array(row.value(3));
        const auto names=array(row.value(4));
        bool exact=modes.isEmpty() || modes.size()==requestedModes.size();
        for (qsizetype i=0;exact && i<requestedModes.size();++i)
            exact &= (modes.isEmpty() ? "i" : modes.at(i).toString())==requestedModes.at(i) &&
                i<names.size() && names.at(i).toString()==requestedNames.at(i);
        ++sameTypes;
        if (exact) matches << row;
    }
    if (matches.size()!=1) fail("无法唯一确认服务器上的公开包成员签名，请重新读取包或使用原生 SQL。");
    auto routine=definition;
    routine.node.schema=matches.front().value(1).toString();
    routine.node.key=matches.front().value(0).toString();
    readPostgresRoutineCall(db,profile,routine,cancel);
    definition.parameters=routine.parameters;
    for (auto& arg:definition.parameters) {
        arg.database=node.database;
        arg.schema=node.schema;
        arg.key=node.key;
    }
    definition.creationContext["pgCallOverloaded"]=routine.creationContext.value("pgCallOverloaded");
    definition.creationContext["polarMemberOid"]=routine.node.key;
    definition.creationContext["polarMemberNamedCall"]=sameTypes>1;
}
QVector<PublicPackageMember> ivorySqlMembers(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (!ivorySqlPackageMode(db,cancel))
        fail("IvorySQL 公开包成员需要启用 Oracle 兼容模式和标识符大小写互换。");
    if (isSystemCatalogNode(K::IvorySql,node) || node.schema.isEmpty())
        fail("请选择当前数据库中可访问的用户程序包。");
    const auto members=run(db,
        "SELECT k.oid::text,s.fno,s.proc_name,s.kind,s.nargs,s.rettypname,pg_catalog.current_database() "
        "FROM pg_catalog.pg_package k JOIN pg_catalog.pg_namespace n ON n.oid=k.pkgnamespace "
        "JOIN pg_catalog.pg_get_subprocs_in_package() s ON s.oid=k.oid AND s.namespace=n.oid "
        "WHERE n.nspname=$1 AND k.pkgname=$2 ORDER BY s.proc_name,s.fno",
        cancel,1000,{node.schema,packageName(node)});
    const auto arguments=run(db,
        "SELECT s.fno,a.ordinality,COALESCE(s.argnames[a.ordinality::integer],''),"
        "s.argmodes[a.ordinality::integer]::text,s.argtypenames[a.ordinality::integer],"
        "CASE WHEN et.typarray=t.oid THEN en.nspname ELSE tn.nspname END,"
        "CASE WHEN et.typarray=t.oid THEN et.typname ELSE t.typname END,"
        "COALESCE(et.typarray=t.oid,false),t.typtype,s.argdefaults[a.ordinality::integer] "
        "FROM pg_catalog.pg_package k JOIN pg_catalog.pg_namespace n ON n.oid=k.pkgnamespace "
        "JOIN pg_catalog.pg_get_subprocs_in_package() s ON s.oid=k.oid AND s.namespace=n.oid "
        "CROSS JOIN LATERAL pg_catalog.unnest(s.argtypes::oid[]) WITH ORDINALITY a(typ,ordinality) "
        "LEFT JOIN pg_catalog.pg_type t ON t.oid=a.typ LEFT JOIN pg_catalog.pg_namespace tn ON tn.oid=t.typnamespace "
        "LEFT JOIN pg_catalog.pg_type et ON et.oid=t.typelem LEFT JOIN pg_catalog.pg_namespace en ON en.oid=et.typnamespace "
        "WHERE n.nspname=$1 AND k.pkgname=$2 AND (s.kind::text='p' OR a.ordinality>1) "
        "ORDER BY s.fno,a.ordinality",cancel,8192,{node.schema,packageName(node)});
    QHash<int,QVector<QVector<QVariant>>> parameters;
    for (const auto& row:arguments.rows) parameters[row.value(0).toInt()] << row;
    QVector<PublicPackageMember> result;
    QSet<QString> seen;
    for (const auto& row:members.rows) {
        const auto database=row.value(6).toString();
        const auto packageOid=row.value(0).toString();
        const auto number=row.value(1).toInt();
        const auto kind=row.value(3).toString();
        const auto signature=parameters.take(number);
        if (database.isEmpty() || (!node.database.isEmpty() && node.database!=database) ||
            !packageOid.toUInt() || number<0 || (kind!="f" && kind!="p") || signature.size()!=row.value(4).toInt())
            fail("IvorySQL 返回了不完整的公开包签名，请刷新目录。");
        auto member=node;
        member.database=database;
        member.kind=kind=="f" ? "function" : "procedure";
        member.object=member.name=row.value(2).toString();
        member.expandable=true;
        member.tableProperties["packageName"]=packageName(node);
        member.tableProperties["ivoryReturnType"]=row.value(5).toString();
        PublicPackageMember entry;
        QStringList inputs;
        QByteArray identity;
        for (const auto& field:signature) {
            const auto mode=field.value(3).toString();
            if (mode!="i" && mode!="o" && mode!="b") fail("IvorySQL 返回了未知的包参数模式。");
            auto argument=member;
            argument.kind="parameter";
            argument.expandable=false;
            argument.name=field.value(2).toString();
            if (argument.name.isEmpty()) argument.name="$"+field.value(1).toString();
            const auto type=field.value(4).toString();
            argument.detail=(mode=="i" ? "IN " : mode=="o" ? "OUT " : "INOUT ")+type;
            const auto hasType=!field.value(5).toString().isEmpty() && !field.value(6).toString().isEmpty();
            argument.tableProperties={{"pgArgMode",mode},{"pgArgTypeSchema",field.value(5)},
                {"pgArgTypeName",field.value(6)},{"pgArgArray",QStringList{"t","true","1"}.contains(field.value(7).toString())},
                {"pgPseudoType",!hasType || field.value(8).toString()=="p"},
                {"defaulted",mode=="i" && !field.value(9).isNull() && field.value(9).toString()!="_NULL_"}};
            if (mode!="o") inputs << type;
            identity+=QJsonDocument(QJsonArray{argument.name,mode,type,field.value(5).toString(),
                field.value(6).toString()}).toJson(QJsonDocument::Compact);
            entry.parameters << std::move(argument);
        }
        member.detail=inputs.join(", ");
        member.key=packageOid+":"+QString::number(number)+":"+QString::fromLatin1(
            QCryptographicHash::hash(identity,QCryptographicHash::Sha256).toHex());
        if (member.name.isEmpty() || seen.contains(member.key)) fail("IvorySQL 包成员身份不唯一。");
        seen.insert(member.key);
        for (auto& argument:entry.parameters) argument.key=member.key;
        entry.node=std::move(member);
        result << std::move(entry);
    }
    return result;
}

SourceDefinition readIvorySqlMember(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                                    const Cancellation& cancel) {
    const auto candidates=ivorySqlMembers(db,node,cancel);
    const auto selected=std::find_if(candidates.cbegin(),candidates.cend(),[&](const auto& member) {
        return node.key==member.node.key && node.object==member.node.object && node.kind==member.node.kind;
    });
    if (selected==candidates.cend()) fail("公开包成员签名已变化，请刷新目录。");
    const auto specification=publicPackageSpecification(db,profile,node,cancel);
    SourceDefinition definition;
    try {
        definition=readPackageDefinition(db,profile,packageMemberBody(node),cancel);
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        definition.sql=specification.sql;
        definition.creationContext["readOnlyDefinition"]=true;
        definition.creationContext["readOnlyReason"]="包体源码不可见。此处显示公开规范。";
    }
    definition.node=selected->node;
    definition.exists=true;
    definition.parameters=selected->parameters;
    definition.creationContext["memberSpecHash"]=QString::fromLatin1(
        QCryptographicHash::hash(specification.sql.toUtf8(),QCryptographicHash::Sha256).toHex());
    definition.creationContext["ivoryCallIdentifiers"]=true;
    const auto sameName=[&](const auto& member) { return member.node.kind==node.kind && member.node.object==node.object; };
    definition.creationContext["pgCallOverloaded"]=std::count_if(candidates.cbegin(),candidates.cend(),sameName)>1;
    const auto sameTypes=[&](const auto& member) { return sameName(member) && member.node.detail==selected->node.detail; };
    definition.creationContext["polarMemberNamedCall"]=std::count_if(candidates.cbegin(),candidates.cend(),sameTypes)>1;
    if (node.kind=="function" && std::any_of(definition.parameters.cbegin(),definition.parameters.cend(),
            [](const auto& param) { return param.tableProperties.value("pgArgMode").toString()!="i"; }))
        definition.creationContext["pgCallUnavailable"]="带 OUT 或 IN OUT 参数的 PL/iSQL 函数请在 PL/iSQL 块中执行。";
    return definition;
}

CatalogResult postgresCatalogMembers(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                               const Cancellation& cancel) {
    if (profile.driver==K::MogDb && !mogDbPackageMode(db,cancel))
        fail("公开包成员仅在 MogDB 的 A 兼容模式中可用。");
    CatalogResult result;
    const bool kingbase=profile.driver==K::Kingbase;
    const bool openTenBase=profile.driver==K::OpenTenBase;
    QString sql=openTenBase ?
        "SELECT p.oid::text,p.proname,p.prokind::text,pg_catalog.pg_get_function_identity_arguments(p.oid),"
        "pg_catalog.current_database(),k.oid::text FROM pg_catalog.pg_package k "
        "JOIN pg_catalog.pg_namespace n ON n.oid=k.pkgnamespace "
        "JOIN pg_catalog.pg_proc p ON p.oid=ANY(k.pkgfunc) AND p.pronamespace=k.pkgcrrspndingns "
        "WHERE n.nspname=? AND k.pkgname=? AND p.prokind IN ('f','p') ORDER BY p.proname,p.oid" : kingbase ?
        "SELECT p.oid::text,p.proname,p.prokind::text,sys_catalog.sys_get_function_identity_arguments(p.oid),"
        "sys_catalog.current_database(),k.oid::text FROM sys_catalog.sys_package k "
        "JOIN sys_catalog.sys_namespace n ON n.oid=k.pkgnamespace "
        "JOIN sys_catalog.sys_proc p ON p.oid=ANY(k.pkgspecfuncs) AND p.pronamespace=k.pkgnamespace "
        "WHERE n.nspname=? AND k.pkgname=? AND p.prokind IN ('f','p') ORDER BY p.proname,p.oid" :
        "SELECT p.oid::text,p.proname,p.prokind::text,pg_get_function_identity_arguments(p.oid),"
        "pg_catalog.current_database(),k.oid::text FROM pg_catalog.gs_package k "
        "JOIN pg_catalog.pg_namespace n ON n.oid=k.pkgnamespace "
        "JOIN pg_catalog.pg_proc p ON p.propackageid=k.oid AND p.pronamespace=k.pkgnamespace "
        "WHERE n.nspname=? AND k.pkgname=? AND NOT p.proisprivate AND p.prokind IN ('f','p') ORDER BY p.proname,p.oid";
    if (!usesPostgresJdbcBindings(profile.driver))
        sql.replace("n.nspname=? AND k.pkgname=?","n.nspname=$1 AND k.pkgname=$2");
    const auto members=run(db,sql,cancel,1000,{node.schema,packageName(node)});
    for (const auto& row:members.rows) {
        auto member=node;
        member.database=row.value(4).toString();
        if ((!node.database.isEmpty() && member.database!=node.database) ||
            !row.value(0).toUInt() || !row.value(5).toUInt()) fail("包成员身份发生变化，请刷新。");
        member.kind=row.value(2).toString()=="p" ? "procedure" : "function";
        member.name=member.object=row.value(1).toString();
        member.key=row.value(0).toString();
        member.detail=row.value(3).toString();
        member.tableProperties["packageName"]=packageName(node);
        member.tableProperties["openGaussPackageOid"]=row.value(5).toString();
        member.expandable=true;
        result.nodes << std::move(member);
    }
    return result;
}

SourceDefinition readPostgresCatalogMember(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                     const Cancellation& cancel) {
    const auto members=postgresCatalogMembers(db,profile,node,cancel);
    const auto selected=std::find_if(members.nodes.cbegin(),members.nodes.cend(),[&](const auto& item) {
        return node.key==item.key && node.kind==item.kind && node.object==item.object &&
            node.detail==item.detail && node.tableProperties.value("openGaussPackageOid")==item.tableProperties.value("openGaussPackageOid");
    });
    if (selected==members.nodes.cend()) fail("公开包成员已被修改，请刷新目录。");
    const auto specification=publicPackageSpecification(db,profile,node,cancel);
    SourceDefinition definition;
    try {
        definition=readPackageDefinition(db,profile,packageMemberBody(node),cancel);
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        definition.sql=specification.sql;
        definition.creationContext["readOnlyDefinition"]=true;
        definition.creationContext["readOnlyReason"]="包体源码不可见。此处显示公开规范。";
    }
    definition.node=*selected;
    definition.exists=true;
    definition.creationContext["memberSpecHash"]=QString::fromLatin1(
        QCryptographicHash::hash(specification.sql.toUtf8(),QCryptographicHash::Sha256).toHex());
    readPostgresRoutineCall(db,profile,definition,cancel);
    if (profile.driver==K::OpenTenBase && definition.creationContext.value("readOnlyDefinition").toBool())
        definition.creationContext["pgCallUnavailable"]="包体不可见或尚未创建，请先加载完整包体。";
    return definition;
}

}
bool supportsPackageMembers(K k){return usesOracleSql(k) || k==K::XuguDb || k==K::Oscar || k==K::SunDb || k==K::GBase8s || k==K::Db2 || k==K::Firebird || k==K::MariaDB || k==K::GoldenDb || k==K::PolarDbPostgres || k==K::IvorySql || k==K::HighGo || k==K::OpenTenBase || usesGaussCatalog(k) || usesPostgresJdbcBindings(k) || usesSchemaOnlyJdbc(k);}
CatalogNode packageMemberBody(const CatalogNode& n){auto body=n;body.kind="packageBody";body.object=body.name=packageName(n);body.key.clear();body.tableProperties.remove("packageName");body.tableProperties.remove("routineKind");return body;}
CatalogResult loadPackageMembers(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    CatalogResult out;try{
        if(!supportsPackageMembers(p.driver))return out;
        if(n.kind=="parameters"){auto member=n;member.kind=n.tableProperties.value("routineKind").toString();out.nodes=readPackageMember(db,p,member,c).parameters;return out;}
        if(isPackageMember(n)){auto folder=n;folder.kind="parameters";folder.name="参数";folder.tableProperties["routineKind"]=n.kind;out.nodes<<folder;return out;}
        if (p.driver == K::Db2) return db2PackageMembers(db,n,c);
        if ((usesPostgresJdbcBindings(p.driver) || usesGaussCatalog(p.driver) || p.driver==K::OpenTenBase) && p.driver!=K::UxDb)
            return postgresCatalogMembers(db,p,n,c);
        if (p.driver==K::IvorySql) {
            for (const auto& member:ivorySqlMembers(db,n,c)) out.nodes << member.node;
            return out;
        }
        if (p.driver == K::Dameng) return damengMembers(db, n, c);
        if (p.driver == K::YashanDb || p.driver == K::MariaDB || p.driver == K::GoldenDb || p.driver==K::PolarDbPostgres || p.driver==K::UxDb || p.driver==K::HighGo || p.driver==K::XuguDb || p.driver==K::Oscar || p.driver==K::SunDb || p.driver==K::GBase8s) {
            const auto members = publicPackageMembers(publicPackageSpecification(db,p,n,c),p.driver);
            for (const auto& member : members) out.nodes << member.node;
            return out;
        }
        const auto r=run(db,usesOracleSql(p.driver)?
            "SELECT p.procedure_name,CASE WHEN EXISTS(SELECT 1 FROM all_arguments a WHERE a.owner=p.owner AND a.package_name=p.object_name AND a.subprogram_id=p.subprogram_id AND a.position=0 AND a.data_level=0) THEN 'function' ELSE 'procedure' END,p.subprogram_id FROM all_procedures p WHERE p.owner="+lit(n.schema)+" AND p.object_name="+lit(n.object)+" AND p.procedure_name IS NOT NULL ORDER BY p.procedure_name,p.subprogram_id":
            "SELECT TRIM(TRAILING FROM RDB$FUNCTION_NAME),'function',TRIM(TRAILING FROM RDB$FUNCTION_NAME) FROM RDB$FUNCTIONS WHERE RDB$PACKAGE_NAME="+lit(n.object)+" AND COALESCE(RDB$PRIVATE_FLAG,0)=0 UNION ALL SELECT TRIM(TRAILING FROM RDB$PROCEDURE_NAME),'procedure',TRIM(TRAILING FROM RDB$PROCEDURE_NAME) FROM RDB$PROCEDURES WHERE RDB$PACKAGE_NAME="+lit(n.object)+" AND COALESCE(RDB$PRIVATE_FLAG,0)=0 ORDER BY 1,2",c);
        QMap<QString,QStringList> signatures;
        if(usesOracleSql(p.driver)){const auto args=run(db,"SELECT subprogram_id,argument_name,in_out,position,data_type,type_owner,type_name,type_subname FROM all_arguments WHERE owner="+lit(n.schema)+" AND package_name="+lit(n.object)+" AND data_level=0 ORDER BY subprogram_id,sequence",c,10000);
            for(const auto& arg:args.rows)if(arg[3].toInt()!=0 && arg[2].toString()!="OUT")signatures[arg[0].toString()]<<oracleType(arg.mid(1));}
        for(const auto& row:r.rows){auto member=n;member.kind=row[1].toString().trimmed();member.name=member.object=row[0].toString();member.key=row[2].toString();member.tableProperties["packageName"]=n.object;member.detail=usesOracleSql(p.driver)?signatures.value(member.key).join(", "):QString{};if(p.driver==K::Firebird)member.tableProperties["routineIdentityLabel"]=n.object+"."+member.object;member.expandable=true;out.nodes<<member;}

    }catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=c->load();}return out;
}
SourceDefinition readPackageMember(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    if(!supportsPackageMembers(p.driver) || !isPackageMember(n))fail("此数据库未提供独立包成员目录");
    if (p.driver == K::Db2) return readDb2PackageMember(db,p,n,c);
    if (p.driver==K::IvorySql) return readIvorySqlMember(db,p,n,c);
    if ((usesPostgresJdbcBindings(p.driver) || usesGaussCatalog(p.driver) || p.driver==K::OpenTenBase) && p.driver!=K::UxDb)
        return readPostgresCatalogMember(db,p,n,c);
    if (p.driver == K::YashanDb || p.driver == K::MariaDB || p.driver == K::GoldenDb || p.driver==K::PolarDbPostgres || p.driver==K::UxDb || p.driver==K::HighGo || p.driver==K::XuguDb || p.driver==K::Oscar || p.driver==K::SunDb || p.driver==K::GBase8s) {
        const auto specification = publicPackageSpecification(db, p, n, c);
        const auto declarations = publicPackageMembers(specification,p.driver);
        QVector<PublicPackageMember> matches;
        for (const auto& member : declarations)
            if (member.node.key == n.key && member.node.name == n.object && member.node.kind == n.kind)
                matches << member;
        if (matches.size() != 1) fail("公开包成员签名已变化或不唯一，请重新读取。");
        SourceDefinition definition;
        try {
            definition = readPackageDefinition(db,p,packageMemberBody(n),c);
        } catch (const std::exception&) {
            if (c->load()) throw;
            definition.sql = specification.sql;
            definition.creationContext["readOnlyDefinition"] = true;
            definition.creationContext["readOnlyReason"] = "包体源码不可见。此处显示公开规范，仍可调用成员。";
        }
        definition.node = n;
        definition.exists = true;
        definition.parameters = matches.front().parameters;
        if (p.driver == K::GoldenDb) {
            const auto count = std::count_if(declarations.cbegin(),declarations.cend(),[&](const auto& member) {
                return member.node.kind==n.kind && member.node.object==n.object;
            });
            definition.creationContext["goldenDbMemberOverloaded"] = count > 1;
        }
        if (p.driver == K::MariaDB)
            definition.creationContext["packageSpecSqlMode"] = specification.sqlMode;
        if (p.driver==K::XuguDb || p.driver==K::SunDb || p.driver==K::GBase8s)
            for (auto& argument:definition.parameters)
                if (argument.detail.startsWith("IN OUT ")) argument.detail.replace(0,7,"INOUT ");
        if (p.driver==K::GBase8s) {
            const auto current=db.execute("SELECT USER FROM systables WHERE tabid=1",{2,8192,1024},c);
            const auto user=current.rows.value(0).value(0).toString().trimmed();
            if (current.cancelled || c->load()) fail("操作已停止。");
            if (!current.error.isEmpty() || current.truncated || current.cellTruncated ||
                current.rows.size()!=1 || user.isEmpty()) fail("未能确认 GBase 8s 包成员会话身份。");
            definition.node.tableProperties["gbase8sMemberUser"]=user;
        }
        definition.creationContext["memberSpecHash"] = QString::fromLatin1(
            QCryptographicHash::hash(specification.sql.toUtf8(), QCryptographicHash::Sha256).toHex());
        if (p.driver==K::UxDb || p.driver==K::HighGo) {
            const auto count=std::count_if(declarations.cbegin(),declarations.cend(),[&](const auto& member) {
                return member.node.kind==n.kind && member.node.object==n.object;
            });
            try { readPackageMemberCallTypes(db,p.driver,definition,count>1,c); }
            catch (const std::exception& error) {
                if (c->load()) throw;
                definition.creationContext["pgCallUnavailable"]=QString::fromUtf8(error.what());
            }
        }
        if (p.driver==K::PolarDbPostgres) {
            try { readPolarMemberCall(db,p,definition,c); }
            catch (const std::exception& error) {
                if (c->load()) throw;
                definition.creationContext["pgCallUnavailable"]=QString::fromUtf8(error.what());
            }
        }
        return definition;
    }
    if (p.driver == K::Dameng) {
        auto args = damengParameters(db,n,c);
        try {
            auto definition = readPackageDefinition(db,p,packageMemberBody(n),c);
            definition.node = n;
            definition.parameters = args;
            if (!definition.creationContext["wrapped"].toBool())
                definition.creationContext["memberSpecHash"] = specHash(db,p,n,c);
            return definition;
        } catch (const std::exception&) {
            if (c->load()) throw;
            SourceDefinition definition;
            definition.node = n;
            definition.exists = true;
            definition.parameters = args;
            definition.creationContext["readOnlyDefinition"] = true;
            definition.creationContext["readOnlyReason"] = "可调用此达梦公开包成员。当前没有可编辑的完整包体定义。";
            return definition;
        }
    }
    auto d=readPackageDefinition(db,p,packageMemberBody(n),c);d.node=n;
    if(d.creationContext["wrapped"].toBool())fail("所属包体源码已包装，不能完整编辑成员");
    d.parameters=usesOracleSql(p.driver)?oracleParameters(db,n,c):readFirebirdPackageParameters(db,n,c);
    if(p.driver==K::Firebird && n.kind=="procedure"){
        const auto r=run(db,"SELECT RDB$PROCEDURE_TYPE FROM RDB$PROCEDURES WHERE RDB$PACKAGE_NAME="+lit(packageName(n))+" AND RDB$PROCEDURE_NAME="+lit(n.object)+" AND COALESCE(RDB$PRIVATE_FLAG,0)=0",c,2);
        if(r.rows.size()!=1)fail("包成员身份已变化");d.creationContext["selectable"]=r.rows[0][0].toInt()==1;
    }
    d.creationContext["memberSpecHash"]=specHash(db,p,n,c);return d;
}
SourceDesignResult applyPackageMember(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& n,const QString& text,bool remove,const Cancellation& c){
    SourceDesignResult out;out.definition=before;
    try{
        if (before.creationContext.value("readOnlyDefinition").toBool())
            fail("当前只能查看公开规范，不能修改包体。");
        if(remove || !before.exists)fail("包成员的增删请通过完整包规范和包体完成");
        if(!supportsPackageMembers(p.driver) || !isPackageMember(n) || n.kind!=before.node.kind || n.object!=before.node.object || n.schema!=before.node.schema || n.database!=before.node.database || n.key!=before.node.key || packageName(n)!=packageName(before.node))fail("不能改变包成员身份，请重新读取");
        if(p.readOnly || p.http.enabled)fail("保存包成员需要可写直连或 SSH 会话");
        auto connection=scopeDatabase(p,n);
        if (p.driver==K::PolarDbPostgres || usesGaussJdbc(p.driver)) connection.advanced.initialSql.clear();
        if (p.driver==K::GBase8s) connection=informixObjectProfile(connection,n,InformixSqlMode::Oracle);
        auto db=connectDatabase(connection);const auto fresh=readPackageMember(*db,connection,n,c);
        if(fresh.creationContext["memberSpecHash"]!=before.creationContext["memberSpecHash"])fail("包规范已变化，请重新读取后保存包体");
        auto baseline=before;baseline.node=packageMemberBody(n);baseline.creationContext.remove("memberSpecHash");baseline.creationContext.remove("selectable");baseline.creationContext.remove("goldenDbMemberOverloaded");
        for (const auto& field:{"pgCallOverloaded","pgCallUnavailable","polarMemberOid","polarMemberNamedCall","ivoryCallIdentifiers","openGaussCall","pgRoutineLanguage"})
            baseline.creationContext.remove(field);
        out=applyPackageChanges(*db,connection,baseline,baseline.node,text,false,c);
        if(out.applied && out.refreshError.isEmpty() && usesOracleSql(p.driver)){
            const auto errors=run(*db,"SELECT line,position,text FROM all_errors WHERE owner="+lit(n.schema)+" AND name="+lit(packageName(n))+" AND type='PACKAGE BODY' AND attribute='ERROR' ORDER BY sequence",c);
            if(!errors.rows.isEmpty()){
                QString diagnostics;for(const auto& row:errors.rows)diagnostics+=QString("%1:%2 %3\n").arg(row[0].toString(),row[1].toString(),row[2].toString());
                const auto restored=applyPackageChanges(*db,p,out.definition,baseline.node,before.sql,false,cancellation());
                out.applied=false;out.restored=restored.applied && restored.refreshError.isEmpty();out.partial=!out.restored;
                out.error="包体编译失败：\n"+diagnostics;if(!out.restored)out.warning+="\n恢复原包体失败："+restored.error+restored.refreshError;
                out.definition=before;return out;
            }
        }
        if(out.applied && out.refreshError.isEmpty()){
            try{out.definition=readPackageMember(*db,p,n,c);}catch(const std::exception& e){out.refreshError=QString::fromUtf8(e.what());out.definition.node=n;out.definition.parameters=before.parameters;}
        }else {out.definition.node=n;out.definition.parameters=before.parameters;out.definition.creationContext=before.creationContext;}
    }catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=c->load();}return out;
}
}
