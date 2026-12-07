#include "teradata_source.hpp"
#include "exasol_routines.hpp"
#include "olap_routines.hpp"
#include "vertica_routines.hpp"
#include "quesail/databend_routines.hpp"
#include "quesail/vendor_routines.hpp"
#include "quesail/standard_routines.hpp"
#include "quesail/package_members.hpp"
#include "quesail/iris_sources.hpp"
#include "quesail/redshift_routines.hpp"
#include "quesail/expression_routines.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/table_design.hpp"
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
bool h2(K k) { return k==K::H2 || k==K::H2Legacy; }
QString q(QString s) {
    if(s.isEmpty() || s.contains(QChar(0)) || s.size()>1024)fail("对象标识符无效");
    return '"' + s.replace("\"","\"\"") + '"';
}
QString lit(QString s) {
    if(s.contains(QChar(0)))fail("对象标识符包含空字符");
    return "'" + s.replace("'","''") + "'";
}
QString qualified(const ConnectionProfile& p,const CatalogNode& n) {
    return (p.driver==K::Firebird || n.schema.isEmpty() ? QString{} : q(n.schema)+".")+q(n.object);
}
QueryResult run(Database& db,const QString& sql,const Cancellation& c,int rows=1000) {
    if(c->load())fail("操作已停止");
    auto r=db.executeDefinition(sql,{rows,4*1024*1024,1024*1024},c);
    if(r.cancelled)fail("操作已停止");
    if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("例程定义或参数超过完整读取上限");
    return r;
}
void tx(Database& db,TransactionAction action,const Cancellation& c) {
    auto r=db.transaction(action,c);
    if(r.cancelled)fail("操作已停止");
    if(!r.error.isEmpty())fail(r.error);
}
struct Header {
    QString kind,name,schema;
    int begin=0,end=0,operationEnd=0;
};
Header header(const QString& sql,K k) {
    const auto bytes=sql.toUtf8();
    const auto dialect=h2(k) ? sql::Dialect::PostgreSQL : scriptDialect(k);
    auto parsed=sql::lex(bytes.toStdString(),dialect);
    if(!parsed.diagnostics.empty())fail(QString::fromStdString(parsed.diagnostics.front().message));
    QVector<sql::Token> tokens;
    for(auto t:parsed.tokens)if(t.kind!=sql::TokenKind::Comment)tokens<<t;
    const auto word=[&](int i) {
        return i>=0 && i<tokens.size()
            ? QString::fromUtf8(bytes.mid(tokens[i].begin,tokens[i].end-tokens[i].begin)) : QString{};
    };
    const auto is=[&](int i,const char* value) {
        return i>=0 && i<tokens.size() && tokens[i].kind==sql::TokenKind::Word &&
            word(i).compare(QLatin1String(value),Qt::CaseInsensitive)==0;
    };
    if(!is(0,"CREATE"))fail("例程编辑器需要完整的 CREATE 定义");
    int i=1;
    if(is(i,"OR") && (is(i+1,"REPLACE") || is(i+1,"ALTER")))i+=2;
    Header out;out.operationEnd=tokens.value(i-1).end;
    if(is(i,"FORCE") && h2(k)){out.operationEnd=tokens[i].end;++i;}
    if(is(i,"ALIAS") && h2(k))out.kind="alias";
    else if(is(i,"FUNCTION"))out.kind="function";
    else if(is(i,"PROCEDURE"))out.kind="procedure";
    else fail("定义中的例程类型不匹配");
    ++i;
    // IF NOT EXISTS could silently preserve another object and is deliberately removed on save.
    if(is(i,"IF") && is(i+1,"NOT") && is(i+2,"EXISTS"))i+=3;
    auto name=[&](int index) {
        if(index>=tokens.size())fail("例程名称不完整");
        const auto t=tokens[index];auto text=word(index);
        if(t.kind==sql::TokenKind::Identifier)return text.mid(1,text.size()-2).replace("\"\"","\"");
        if(t.kind!=sql::TokenKind::Word)fail("例程名称无效");
        return text.toUpper();
    };
    out.begin=tokens.value(i).begin;out.name=name(i);out.end=tokens[i].end;
    if(word(i+1)=="."){out.schema=out.name;out.name=name(i+2);out.end=tokens[i+2].end;}
    if(word(i+3)==".")fail("请使用当前数据库中的 Schema 和例程名称");
    return out;
}
QString creationSql(const QString& input,const ConnectionProfile& p,const CatalogNode& n,bool replace) {
    if(input.contains(QChar(0)) || input.toUtf8().size()>4*1024*1024)fail("定义无效或超过 4 MB");
    auto found=header(input,p.driver);
    if(found.name!=n.object || (h2(p.driver) ? found.kind!="alias" : found.kind!=n.kind) ||
       (!found.schema.isEmpty() && found.schema!=n.schema) ||
       (p.driver==K::Firebird && !found.schema.isEmpty()))
        fail("定义中的名称、类型或 Schema 与当前例程不一致");
    const auto bytes=input.toUtf8();
    const auto spans=sql::splitStatements(bytes.toStdString(),h2(p.driver)?sql::Dialect::PostgreSQL:scriptDialect(p.driver));
    if(spans.size()!=1)fail("对象编辑器一次只保存一个例程定义");
    // Qualify the target even when a user pasted an unqualified CREATE statement.
    auto text=bytes;
    text.replace(found.begin,found.end-found.begin,qualified(p,n).toUtf8());
    text.replace(0,found.operationEnd,replace ?
        (p.driver==K::Firebird ? "CREATE OR ALTER" : "CREATE OR REPLACE") : "CREATE");
    return QString::fromUtf8(text).trimmed();
}
QString db2Predicate(const CatalogNode& n,bool exact) {
    if(exact && n.key.isEmpty())fail("请刷新目录并选择带有 SPECIFIC NAME 的例程");
    return " ROUTINESCHEMA="+lit(n.schema)+" AND ROUTINENAME="+lit(n.object)+
        " AND ROUTINETYPE="+lit(n.kind=="procedure"?"P":"F")+" AND ROUTINEMODULEID IS NULL"+
        (exact?" AND SPECIFICNAME="+lit(n.key):QString{});
}
void parameter(SourceDefinition& d,QString name,QString mode,QString type) {
    CatalogNode n=d.node;n.kind="parameter";n.name=std::move(name);n.detail=mode+" "+type;n.expandable=false;
    d.parameters<<n;
}
QString sizedType(QString type,int length,int scale) {
    if(type=="VARCHAR" || type=="CHARACTER" || type=="CHAR" || type=="VARBINARY" ||
       type=="BINARY" || type=="CLOB" || type=="BLOB" || type=="DBCLOB")
        return type+"("+QString::number(length)+")";
    if(type=="DECIMAL" || type=="NUMERIC")return type+"("+QString::number(length)+","+QString::number(scale)+")";
    return type;
}
QString firebirdType(const QVector<QVariant>& row) {
    const auto domain=row.value(2).toString().trimmed();
    const bool reference=row.value(3).toInt()==1;
    const auto relation=row.value(4).toString().trimmed(),field=row.value(5).toString().trimmed();
    if(!relation.isEmpty() && !field.isEmpty())return "TYPE OF COLUMN "+q(relation)+"."+q(field);
    if(!domain.startsWith("RDB$"))return (reference ? "TYPE OF " : "")+q(domain);
    if(row.value(16).toInt()>0)fail("数组参数需要使用 SQL 专用迁移");
    const int code=row.value(8).toInt(),subtype=row.value(9).toInt(),precision=row.value(10).toInt();
    QString type;
    if((code==7 || code==8 || code==16 || code==26) && (subtype==1 || subtype==2) && precision>0)
        type=QString(subtype==1?"NUMERIC(%1,%2)":"DECIMAL(%1,%2)").arg(precision).arg(-row.value(11).toInt());
    else {
        static const QMap<int,QString> names{{7,"SMALLINT"},{8,"INTEGER"},{10,"FLOAT"},{12,"DATE"},
            {13,"TIME"},{16,"BIGINT"},{23,"BOOLEAN"},{24,"DECFLOAT(16)"},{25,"DECFLOAT(34)"},
            {26,"INT128"},{27,"DOUBLE PRECISION"},{28,"TIME WITH TIME ZONE"},
            {29,"TIMESTAMP WITH TIME ZONE"},{35,"TIMESTAMP"}};
        type=names.value(code);
        if(code==14 || code==37)
            type=QString(code==14?"CHAR(%1)":"VARCHAR(%1)").arg(row.value(12).isNull()?row.value(13).toInt():row.value(12).toInt());
        if(code==261)type="BLOB SUB_TYPE "+QString::number(subtype);
        if(type.isEmpty())fail("目录包含无法完整重建的参数类型");
    }
    const auto charset=row.value(14).toString().trimmed();
    if(!charset.isEmpty() && (code==14 || code==37 || (code==261 && subtype==1)))type+=" CHARACTER SET "+q(charset);
    return type;
}
QString firebirdParameterSql(const CatalogNode& n) {
    const bool procedure=n.kind=="procedure";
    const QString object=procedure?"PROCEDURE":"FUNCTION",member=procedure?"PARAMETER":"ARGUMENT";
    const auto package=n.tableProperties.value("packageName").toString();
    const auto scope=package.isEmpty()?QString(" IS NULL"):"="+lit(package);
    return "SELECT TRIM(TRAILING FROM r.RDB$"+member+"_NAME),"+
        (procedure?QString("r.RDB$PARAMETER_TYPE"):"CASE WHEN r.RDB$ARGUMENT_POSITION=p.RDB$RETURN_ARGUMENT THEN 1 ELSE 0 END")+
        ",TRIM(r.RDB$FIELD_SOURCE),r.RDB$"+member+"_MECHANISM,TRIM(r.RDB$RELATION_NAME),TRIM(r.RDB$FIELD_NAME),"
        "r.RDB$NULL_FLAG,r.RDB$DEFAULT_SOURCE,f.RDB$FIELD_TYPE,f.RDB$FIELD_SUB_TYPE,f.RDB$FIELD_PRECISION,"
        "f.RDB$FIELD_SCALE,f.RDB$CHARACTER_LENGTH,f.RDB$FIELD_LENGTH,TRIM(cs.RDB$CHARACTER_SET_NAME),"
        "TRIM(co.RDB$COLLATION_NAME),f.RDB$DIMENSIONS FROM RDB$"+(procedure?"PROCEDURE_PARAMETERS":"FUNCTION_ARGUMENTS")+
        " r JOIN RDB$"+object+"S p ON p.RDB$"+object+"_NAME=r.RDB$"+object+"_NAME AND p.RDB$PACKAGE_NAME"+scope+" "
        "JOIN RDB$FIELDS f ON f.RDB$FIELD_NAME=r.RDB$FIELD_SOURCE "
        "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID=f.RDB$CHARACTER_SET_ID "
        "LEFT JOIN RDB$COLLATIONS co ON co.RDB$CHARACTER_SET_ID=f.RDB$CHARACTER_SET_ID AND "
        "co.RDB$COLLATION_ID=COALESCE(r.RDB$COLLATION_ID,f.RDB$COLLATION_ID) "
        "WHERE r.RDB$PACKAGE_NAME"+scope+" AND r.RDB$"+object+"_NAME="+lit(n.object)+
        " ORDER BY 2,r.RDB$"+member+(procedure?"_NUMBER":"_POSITION");
}
QSet<QString> db2Identities(Database& db,const CatalogNode& n,const Cancellation& c) {
    const auto r=run(db,"SELECT SPECIFICNAME FROM SYSCAT.ROUTINES WHERE"+db2Predicate(n,false),c);
    QSet<QString> result;for(const auto& row:r.rows)result.insert(row.value(0).toString());return result;
}
} // namespace

QVector<CatalogNode> readFirebirdPackageParameters(Database& db,const CatalogNode& n,const Cancellation& c) {
    const auto package=n.tableProperties.value("packageName").toString();if(package.isEmpty())fail("缺少所属包名称");
    const QString kind=n.kind=="procedure"?"PROCEDURE":"FUNCTION";
    const auto identity=run(db,"SELECT RDB$"+kind+"_NAME FROM RDB$"+kind+"S WHERE RDB$PACKAGE_NAME="+lit(package)+" AND RDB$"+kind+"_NAME="+lit(n.object)+" AND COALESCE(RDB$PRIVATE_FLAG,0)=0",c,2);
    if(identity.rows.size()!=1)fail("包成员已不存在或身份已变化");
    SourceDefinition d;d.node=n;const auto args=run(db,firebirdParameterSql(n),c);
    for(const auto& row:args.rows){const bool output=row.value(1).toInt()!=0;parameter(d,n.kind=="function" && output?QString("RETURN"):row.value(0).toString(),output?(n.kind=="function"?"RETURN":"OUT"):"IN",firebirdType(row));}
    return d.parameters;
}

QString preserveDb2SpecificName(const QString& input,const CatalogNode& before) {
    if(before.key.isEmpty())fail("缺少原例程的 SPECIFIC NAME，请重新读取");
    const auto bytes=input.toUtf8();const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::Oracle);
    if(!lexed.diagnostics.empty())fail(QString::fromStdString(lexed.diagnostics.front().message));
    QVector<sql::Token> tokens;for(auto t:lexed.tokens)if(t.kind!=sql::TokenKind::Comment)tokens<<t;
    const auto text=[&](int i){return i<0 || i>=tokens.size()?QString{}:QString::fromUtf8(bytes.mid(tokens[i].begin,tokens[i].end-tokens[i].begin));};
    const auto word=[&](int i,const char* s){return i>=0 && i<tokens.size() && tokens[i].kind==sql::TokenKind::Word && text(i).compare(QLatin1String(s),Qt::CaseInsensitive)==0;};
    const auto name=[&](int i){if(i<0 || i>=tokens.size())fail("SPECIFIC NAME 不完整");const auto s=text(i);if(tokens[i].kind==sql::TokenKind::Identifier)return s.mid(1,s.size()-2).replace("\"\"","\"");if(tokens[i].kind!=sql::TokenKind::Word)fail("SPECIFIC NAME 无效");return s.toUpper();};
    int insert=-1;
    for(int i=0;i<tokens.size();++i) {
        if(word(i,"SPECIFIC")) {
            auto specific=name(i+1);QString owner;
            if(text(i+2)=="."){owner=specific;specific=name(i+3);}
            if(specific!=before.key || (!owner.isEmpty() && owner!=before.schema))fail("已有例程的 SPECIFIC NAME 不能改变，请新建重载");
            return input;
        }
        if(word(i,"LANGUAGE") && insert<0)insert=tokens[i].begin;
        if(word(i,"BEGIN") || word(i,"RETURN")){if(insert<0)insert=tokens[i].begin;break;}
    }
    if(insert<0)fail("未找到 SQL 例程主体");
    auto out=bytes;out.insert(insert,("SPECIFIC "+q(before.schema)+"."+q(before.key)+"\n").toUtf8());return QString::fromUtf8(out);
}

QVector<CatalogNode> readDb2RoutineParameters(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.key.isEmpty()) fail("请刷新目录并选择带有 SPECIFIC NAME 的 Db2 例程。");
    const auto module = node.tableProperties.value("packageName").toString();
    const auto placement = module.isEmpty() ? QString(" AND ROUTINEMODULEID IS NULL") :
        " AND ROUTINEMODULENAME=" + lit(module);
    const auto args = run(db,"SELECT PARMNAME,ROWTYPE,TYPENAME,LENGTH,SCALE,TYPESCHEMA,TYPEMODULENAME "
        "FROM SYSCAT.ROUTINEPARMS WHERE ROUTINESCHEMA=" + lit(node.schema) +
        " AND SPECIFICNAME=" + lit(node.key) + placement + " ORDER BY ORDINAL,ROWTYPE",cancel,512);
    SourceDefinition definition;
    definition.node = node;
    for (const auto& arg : args.rows) {
        const auto mode = arg.value(1).toString();
        if (mode == "C" || mode == "S") continue;
        if (!QStringList{"P","B","O","R"}.contains(mode)) fail("Db2 返回了无法识别的例程参数类型。");
        const auto typeSchema = arg.value(5).toString();
        const auto typeModule = arg.value(6).toString();
        const auto type = arg.value(2).toString();
        const auto builtIn = typeSchema.isEmpty() || typeSchema == "SYSIBM";
        const auto name = arg.value(0).toString();
        const auto label = name.isEmpty() ? (mode == "R" ? QString("RETURN") :
            QString("ARG%1").arg(definition.parameters.size()+1)) : name;
        parameter(definition,label,mode == "B" ? "INOUT" : mode == "O" ? "OUT" : mode == "R" ? "RETURN" : "IN",
            builtIn ? sizedType(type,arg.value(3).toInt(),arg.value(4).toInt()) :
                q(typeSchema) + "." + (typeModule.isEmpty() ? QString{} : q(typeModule) + ".") + q(type));
        definition.parameters.last().tableProperties["db2ParameterBuiltin"] = builtIn;
    }
    return definition.parameters;
}
CatalogResult loadRoutineCatalog(Database& db,const ConnectionProfile& p,const CatalogNode& folder,const Cancellation& c) {
    if(p.driver==K::Databend)return loadDatabendRoutines(db,p,folder,c);
    if(usesStandardRoutines(p.driver))return loadStandardRoutines(db,p,folder,c);
    if(isInterSystems(p.driver))return loadIrisSources(db,p,folder,c);
    if(p.driver==K::Exasol)return loadExasolRoutines(db,folder,c);
    if(p.driver==K::Teradata)return loadTeradataSources(db,folder,c);
    if(p.driver==K::Vertica)return loadVerticaRoutines(db,p,folder,c);
    if(p.driver==K::Redshift)return loadRedshiftRoutines(db,p,folder,c);
    if(usesVendorRoutines(p.driver))return loadVendorRoutines(db,p,folder,c);
    if(usesOlapRoutines(p.driver))return loadOlapRoutines(db,p,folder,c);
    if(usesExpressionRoutines(p.driver))return loadExpressionRoutines(db,p,folder,c);
    CatalogResult out;
    if(isRoutineObject(folder.kind)) {
        auto n=folder;n.kind="parameters";n.name="参数";n.expandable=true;out.nodes<<n;return out;
    }
    if(folder.kind=="parameters") {
        auto n=folder;n.kind=folder.tableProperties.value("routineKind",QString("function")).toString();
        out.nodes=readRoutineDefinition(db,p,n,c).parameters;return out;
    }
    const bool procedure=folder.kind=="procedures";
    QString sql;
    if(h2(p.driver)) {
        // Classify void aliases as procedures. If an alias binds mixed
        // overloads, keep one editable definition under Functions.
        sql="SELECT ROUTINE_NAME,'' AS specific_name,MAX(REMARKS) FROM INFORMATION_SCHEMA.ROUTINES "
            "WHERE ROUTINE_TYPE IN ('FUNCTION','PROCEDURE') AND ROUTINE_SCHEMA="+lit(folder.schema)+
            " GROUP BY ROUTINE_NAME HAVING MAX(CASE WHEN ROUTINE_TYPE='FUNCTION' THEN 1 ELSE 0 END)="+
            (procedure?"0":"1")+" ORDER BY ROUTINE_NAME";
    } else if(p.driver==K::Db2) {
        sql="SELECT ROUTINENAME,SPECIFICNAME,REMARKS FROM SYSCAT.ROUTINES WHERE ROUTINESCHEMA="+lit(folder.schema)+
            " AND ROUTINETYPE="+lit(procedure?"P":"F")+" AND ROUTINEMODULEID IS NULL AND ORIGIN NOT IN ('S','B') ORDER BY ROUTINENAME,SPECIFICNAME";
    } else {
        const QString object=procedure?"PROCEDURE":"FUNCTION";
        sql="SELECT TRIM(RDB$"+object+"_NAME),CAST('' AS VARCHAR(1)),RDB$DESCRIPTION FROM RDB$"+object+
            "S WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 AND RDB$PACKAGE_NAME IS NULL ORDER BY 1";
    }
    const auto r=run(db,sql,c);
    for(const auto& row:r.rows) {
        auto n=folder;n.kind=procedure?"procedure":"function";n.name=n.object=row.value(0).toString();
        n.key=row.value(1).toString();n.comment=row.value(2).toString();n.detail=n.key;n.expandable=true;
        n.tableProperties["routineKind"]=n.kind;
        if(p.driver==K::Db2)n.tableProperties["routineSpecificName"]=n.key;
        out.nodes<<n;
    }
    return out;
}

QString routineTemplate(const ConnectionProfile& p,const CatalogNode& n) {
    if(p.driver==K::Databend)return databendRoutineTemplate(n);
    if(usesStandardRoutines(p.driver))return standardRoutineTemplate(p,n);
    if(isInterSystems(p.driver))return irisSourceTemplate(p,n);
    if(p.driver==K::Exasol)return exasolFunctionTemplate(n);
    if(p.driver==K::Teradata)return teradataSourceTemplate(n);
    if(p.driver==K::Vertica)return verticaRoutineTemplate(n);
    if(p.driver==K::Redshift)return redshiftRoutineTemplate(p,n);
    if(usesVendorRoutines(p.driver))return vendorRoutineTemplate(p,n);
    if(usesOlapRoutines(p.driver))return olapRoutineTemplate(p,n);
    if(usesExpressionRoutines(p.driver))return expressionRoutineTemplate(p,n);
    const auto name=qualified(p,n);
    if(h2(p.driver))
        return "CREATE ALIAS "+name+(n.kind=="procedure" ? " AS $$\nvoid quesailProcedure() {\n}\n$$;" :
            " AS $$\nint quesailValue(int value) {\n    return value;\n}\n$$;");
    if(p.driver==K::Db2)
        return n.kind=="function" ? "CREATE FUNCTION "+name+"(p_value INTEGER)\nRETURNS INTEGER\nLANGUAGE SQL\nDETERMINISTIC\nRETURN p_value"
            : "CREATE PROCEDURE "+name+"(IN p_value INTEGER)\nLANGUAGE SQL\nBEGIN ATOMIC\n    DECLARE v_value INTEGER;\n    SET v_value=p_value;\nEND";
    return n.kind=="function" ? "CREATE FUNCTION "+name+"(p_value INTEGER)\nRETURNS INTEGER\nAS\nBEGIN\n    RETURN p_value;\nEND"
        : "CREATE PROCEDURE "+name+"(p_value INTEGER)\nRETURNS (result_value INTEGER)\nAS\nBEGIN\n    result_value=p_value;\n    SUSPEND;\nEND";
}
QString routineDropSql(const ConnectionProfile& p,const CatalogNode& n) {
    if(p.driver==K::Databend)return databendRoutineDropSql(n);
    if(usesStandardRoutines(p.driver))return standardRoutineDropSql(p,n);
    if(isInterSystems(p.driver))return irisSourceDropSql(p,n);
    if(p.driver==K::Exasol)return exasolFunctionDrop(n);
    if(p.driver==K::Teradata)return teradataSourceDropSql(n);
    if(p.driver==K::Vertica)return verticaRoutineDropSql(n);
    if(p.driver==K::Redshift)return redshiftRoutineDropSql(p,n);
    if(usesVendorRoutines(p.driver))return vendorRoutineDropSql(p,n);
    if(usesOlapRoutines(p.driver))return olapRoutineDrop(p,n);
    if(usesExpressionRoutines(p.driver))return expressionRoutineDropSql(p,n);
    if(p.driver==K::Db2) {
        if(n.key.isEmpty())fail("删除 Db2 例程需要精确 SPECIFIC NAME，请刷新目录");
        return "DROP SPECIFIC "+n.kind.toUpper()+" "+q(n.schema)+"."+q(n.key);
    }
    return "DROP "+(h2(p.driver)?QString("ALIAS"):n.kind.toUpper())+" "+qualified(p,n);
}
QString rewriteRoutineTarget(const QString& input,const ConnectionProfile& p,const CatalogNode& n) {
    if(p.driver==K::Databend)return rewriteDatabendRoutine(input,n);
    if(usesStandardRoutines(p.driver))return rewriteStandardRoutine(input,p,n);
    if(p.driver==K::Exasol)return rewriteExasolFunction(input,n);
    if(p.driver==K::Teradata)return rewriteTeradataSource(input,n);
    if(p.driver==K::Vertica)return rewriteVerticaRoutine(input,n);
    if(p.driver==K::Redshift)return rewriteRedshiftRoutine(input,p,n);
    if(usesVendorRoutines(p.driver))return rewriteVendorRoutine(input,p,n);
    if(usesOlapRoutines(p.driver))return rewriteOlapRoutine(input,p,n);
    if(usesExpressionRoutines(p.driver))return rewriteExpressionRoutine(input,p,n);
    const auto found=header(input,p.driver);auto bytes=input.toUtf8();
    bytes.replace(found.begin,found.end-found.begin,qualified(p,n).toUtf8());return QString::fromUtf8(bytes);
}
SourceDefinition readRoutineDefinition(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c) {
    if(p.driver==K::Databend)return readDatabendRoutine(db,p,n,c);
    if(usesStandardRoutines(p.driver))return readStandardRoutine(db,p,n,c);
    if(isInterSystems(p.driver))return readIrisSource(db,p,n,c);
    if(p.driver==K::Exasol)return readExasolFunction(db,n,c);
    if(p.driver==K::Teradata)return readTeradataSource(db,n,c);
    if(p.driver==K::Vertica)return readVerticaRoutine(db,p,n,c);
    if(p.driver==K::Redshift)return readRedshiftRoutine(db,p,n,c);
    if(usesVendorRoutines(p.driver))return readVendorRoutine(db,p,n,c);
    if(usesOlapRoutines(p.driver))return readOlapRoutine(db,p,n,c);
    if(usesExpressionRoutines(p.driver))return readExpressionRoutine(db,p,n,c);
    SourceDefinition d;d.node=n;d.exists=true;
    if(h2(p.driver)) {
        if (n.schema.isEmpty()) fail("请选择带 Schema 的 H2 别名。");
        const auto rows=run(db,"SCRIPT NODATA NOPASSWORDS NOSETTINGS SCHEMA "+quoteIdentifier(n.schema,p.driver),c,10000);
        for(const auto& row:rows.rows) {
            const auto text=row.value(0).toString();
            bool matches=false;
            try {
                const auto found=header(text,p.driver);
                matches=found.kind=="alias" && found.name==n.object && (found.schema.isEmpty() || found.schema==n.schema);
            } catch(const std::exception&) { continue; }
            if (matches) {
                if (!d.sql.isEmpty()) fail("例程身份不唯一");
                d.sql=text;
            }
        }
        if(d.sql.isEmpty())fail("未能完整读取 H2 ALIAS 定义");
        const auto info=run(db,"SELECT REMARKS,COUNT(*) FROM INFORMATION_SCHEMA.ROUTINES WHERE ROUTINE_SCHEMA="+lit(n.schema)+" AND ROUTINE_NAME="+lit(n.object)+" GROUP BY REMARKS",c,2);
        if(info.rows.size()!=1)fail("H2 ALIAS 已发生变化，请刷新目录");
        d.creationContext["comment"]=info.rows[0][0].toString();
        d.creationContext["overloads"]=info.rows[0][1].toInt();
        const auto rows2=run(db,"SELECT SPECIFIC_NAME,PARAMETER_NAME,PARAMETER_MODE,DATA_TYPE,CHARACTER_MAXIMUM_LENGTH,NUMERIC_PRECISION,NUMERIC_SCALE "
            "FROM INFORMATION_SCHEMA.PARAMETERS WHERE SPECIFIC_SCHEMA="+lit(n.schema)+" AND SPECIFIC_NAME IN "
            "(SELECT SPECIFIC_NAME FROM INFORMATION_SCHEMA.ROUTINES WHERE ROUTINE_SCHEMA="+lit(n.schema)+
            " AND ROUTINE_NAME="+lit(n.object)+") ORDER BY SPECIFIC_NAME,ORDINAL_POSITION",c);
        for(const auto& row:rows2.rows) {
            auto name=row.value(1).toString().isEmpty()?QString("RETURN"):row.value(1).toString();
            if(info.rows[0][1].toInt()>1)name=row[0].toString()+" · "+name;
            parameter(d,name,row.value(2).toString().isEmpty()?"RETURN":row.value(2).toString(),row.value(3).toString());
            d.parameters.last().tableProperties["routineSpecificName"]=row[0].toString();
        }
    } else if(p.driver==K::Db2) {
        const auto rows=run(db,"SELECT TEXT,LANGUAGE,QUALIFIER,FUNC_PATH,VALID,CREATE_TIME,ALTER_TIME,FUNCTIONTYPE,ROUTINEID,PARM_COUNT "
            "FROM SYSCAT.ROUTINES WHERE"+db2Predicate(n,true),c,2);
        if(rows.rows.size()!=1)fail("例程不存在或 SPECIFIC NAME 已变化");
        const auto& row=rows.rows.front();d.sql=row.value(0).toString();
        d.creationContext={{"language",row.value(1).toString().trimmed()},{"qualifier",row.value(2).toString()},
            {"path",row.value(3).toString()},{"status",row.value(4).toString()},{"created",row.value(5).toString()},
            {"altered",row.value(6).toString()},{"db2FunctionType",row.value(7).toString().trimmed()},
            {"db2RoutineId",QJsonValue::fromVariant(row.value(8))},
            {"db2ParameterCount",row.value(9).isNull() ? QJsonValue(QJsonValue::Null) : QJsonValue(row.value(9).toInt())}};
        if(row.value(1).toString().trimmed()!="SQL")d.creationContext["readOnlyDefinition"]=true;
        d.parameters=readDb2RoutineParameters(db,n,c);
    } else {
        const bool procedure=n.kind=="procedure";const QString object=procedure?"PROCEDURE":"FUNCTION";
        const auto rows=run(db,"SELECT RDB$"+object+"_SOURCE,"+(procedure?QString("RDB$PROCEDURE_TYPE"):QString("RDB$DETERMINISTIC_FLAG"))+
            ",RDB$ENGINE_NAME,TRIM(RDB$OWNER_NAME) FROM RDB$"+object+"S WHERE RDB$"+object+"_NAME="+lit(n.object)+
            " AND RDB$PACKAGE_NAME IS NULL",c,2);
        if(rows.rows.size()!=1)fail("例程不存在");
        const auto& row=rows.rows.front();
        if(!row.value(2).toString().isEmpty() || row.value(0).toString().trimmed().isEmpty())
            fail("此例程使用外部模块；请使用外部模块的专用 DDL 管理");
        QStringList inputs,outputs;QString result;
        const auto args=run(db,firebirdParameterSql(n),c);
        for(const auto& arg:args.rows) {
            auto type=firebirdType(arg);
            if(arg.value(6).toInt()==1)type+=" NOT NULL";
            const auto collate=arg.value(15).toString().trimmed();
            if(!collate.isEmpty() && (arg.value(8).toInt()==14 || arg.value(8).toInt()==37))type+=" COLLATE "+q(collate);
            const bool output=arg.value(1).toInt()!=0;
            if(!output && !arg.value(7).toString().isEmpty())type+=" "+arg.value(7).toString().trimmed();
            const auto name=arg.value(0).toString().trimmed();
            parameter(d,!procedure && output?"RETURN":name,output?(procedure?"OUT":"RETURN"):"IN",type);
            if(output && !procedure)result=type;
            else (output?outputs:inputs)<<q(name)+" "+type;
        }
        d.sql="CREATE OR ALTER "+object+" "+qualified(p,n)+(inputs.isEmpty()?QString{}:"("+inputs.join(", ")+")");
        if(procedure && !outputs.isEmpty())d.sql+="\nRETURNS ("+outputs.join(", ")+")";
        if(!procedure){if(result.isEmpty())fail("未能读取函数返回类型");d.sql+="\nRETURNS "+result;if(row.value(1).toInt()==1)d.sql+="\nDETERMINISTIC";}
        // SQL SECURITY was introduced in Firebird 4.
        const auto version=db.serverVersion();
        const auto match=QRegularExpression("(?:V|^)([0-9]+)\\.").match(version);
        if(match.hasMatch() && match.captured(1).toInt()>=4) {
            const auto security=run(db,"SELECT RDB$SQL_SECURITY FROM RDB$"+object+"S WHERE RDB$"+object+
                "_NAME="+lit(n.object)+" AND RDB$PACKAGE_NAME IS NULL",c,2);
            if(security.rows.size()!=1)fail("无法读取 SQL SECURITY");
            if(!security.rows[0][0].isNull())d.sql+=security.rows[0][0].toBool()?"\nSQL SECURITY DEFINER":"\nSQL SECURITY INVOKER";
        }
        d.sql+="\nAS\n"+row.value(0).toString().trimmed();d.creationContext={{"owner",row.value(3).toString()},
            {"selectable",procedure && row.value(1).toInt()==1}};
    }
    if(d.sql.trimmed().isEmpty())fail("未能读取完整例程定义，请检查权限");
    return d;
}

SourceDesignResult applyRoutineChanges(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& requested,
                                      const QString& input,bool remove,const Cancellation& c) {
    if(p.driver==K::Databend)return applyDatabendRoutine(p,before,requested,input,remove,c);
    if(usesStandardRoutines(p.driver))return applyStandardRoutine(p,before,requested,input,remove,c);
    if(isInterSystems(p.driver))return applyIrisSource(p,before,requested,input,remove,c);
    if(p.driver==K::Exasol)return applyExasolFunction(p,before,requested,input,remove,c);
    if(p.driver==K::Teradata)return applyTeradataSource(p,before,requested,input,remove,c);
    if(p.driver==K::Vertica)return applyVerticaRoutine(p,before,requested,input,remove,c);
    if(p.driver==K::Redshift)return applyRedshiftRoutine(p,before,requested,input,remove,c);
    if(usesVendorRoutines(p.driver))return applyVendorRoutine(p,before,requested,input,remove,c);
    if(usesOlapRoutines(p.driver))return applyOlapRoutine(p,before,requested,input,remove,c);
    if(usesExpressionRoutines(p.driver))return applyExpressionRoutine(p,before,requested,input,remove,c);
    SourceDesignResult out;out.definition=before;
    std::unique_ptr<Database> db;
    bool transaction=false,committing=false,attempted=false,dropped=false,created=false;
    QVector<CatalogNode> originalParameters;
    auto n=requested;
    try {
        if(!supportsRoutineDesign(p.driver,n.kind))fail("此数据库不支持这个例程类型");
        if(p.readOnly || p.http.enabled)fail("例程修改需要可写的直连或 SSH 连接");
        if(remove && !before.exists)fail("例程尚未创建");
        if(n.object.isEmpty() || (p.driver!=K::Firebird && n.schema.isEmpty()))fail("请选择带有完整所属位置的例程");
        auto statement=remove?QString{}:creationSql(input,p,n,before.exists && !h2(p.driver));
        db=connectDatabase(p);
        if(!h2(p.driver)){db->setAutoCommit(false);tx(*db,TransactionAction::Begin,c);transaction=true;}
        if(before.exists) {
            const auto fresh=readRoutineDefinition(*db,p,before.node,c);
            if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)fail("例程已被其他会话修改，请重新读取后核对");
            originalParameters=fresh.parameters;
            if(p.driver==K::Db2 && !remove) {
                if(before.creationContext["language"].toString()!="SQL")fail("外部例程请使用对应语言的专用发布流程");
                statement=preserveDb2SpecificName(statement,before.node);
                const auto qualifier=before.creationContext["qualifier"].toString();
                if(!qualifier.isEmpty())run(*db,"SET CURRENT SCHEMA="+q(qualifier),c);
                QStringList path;for(const auto& part:parseIdentifierList(before.creationContext["path"].toString()))path<<q(part);
                if(!path.isEmpty())run(*db,"SET CURRENT PATH="+path.join(","),c);
            }
        }
        const auto prior=p.driver==K::Db2?db2Identities(*db,n,c):QSet<QString>{};
        attempted=true;
        if(remove || (h2(p.driver) && before.exists)) {
            run(*db,routineDropSql(p,before.node),c);dropped=true;
        }
        if(!remove) {
            run(*db,statement,c);created=true;
            if(h2(p.driver) && before.exists && !before.creationContext["comment"].toString().isEmpty())
                run(*db,"COMMENT ON ALIAS "+qualified(p,n)+" IS "+lit(before.creationContext["comment"].toString()),c);
            if(p.driver==K::Db2) {
                const auto current=db2Identities(*db,n,c);
                if(before.exists && current!=prior)fail("例程参数或 SPECIFIC NAME 已变化；请新建重载，本次修改已回滚");
                if(before.exists) {
                    const auto updated=readRoutineDefinition(*db,p,before.node,c);
                    if(routineInputTypeSignature(updated.parameters)!=routineInputTypeSignature(originalParameters))
                        fail("已有例程的输入参数签名发生变化；请新建重载，本次修改已回滚");
                }
                if(!before.exists) {
                    const auto added=current-prior;
                    if(added.size()!=1)fail("无法唯一确认新建例程，已回滚");
                    n.key=*added.cbegin();
                }
            }
        }
        if(transaction){committing=true;tx(*db,TransactionAction::Commit,c);transaction=false;}
        out.applied=true;out.deleted=remove;out.definition.node=n;out.definition.exists=!remove;
        if(!remove) {
            try {out.definition=readRoutineDefinition(*db,p,n,c);}
            catch(const std::exception& e){out.refreshError=QString::fromUtf8(e.what());out.definition.sql=statement;}
        }
    } catch(const std::exception& e) {
        out.error=QString::fromUtf8(e.what());out.cancelled=c->load();
        if(transaction && db) {
            try{tx(*db,TransactionAction::Rollback,cancellation());out.rolledBack=!committing;out.partial=committing;}
            catch(...){out.partial=true;db.reset();}
        }
        if(h2(p.driver) && dropped && before.exists && !remove) {
            try {
                if(!db || !db->healthy())db=connectDatabase(p);
                if(created)run(*db,routineDropSql(p,n),cancellation());
                run(*db,before.sql,cancellation());
                if(!before.creationContext["comment"].toString().isEmpty())run(*db,"COMMENT ON ALIAS "+qualified(p,n)+" IS "+lit(before.creationContext["comment"].toString()),cancellation());
                out.restored=true;
            } catch(const std::exception& restore){out.warning="恢复原例程失败："+QString::fromUtf8(restore.what());out.partial=true;}
        } else if(attempted && !out.rolledBack && (committing || c->load() || (db && !db->healthy())))out.partial=true;
    }
    return out;
}
} // namespace quesail
