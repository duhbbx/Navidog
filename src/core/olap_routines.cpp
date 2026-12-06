#include "olap_routines.hpp"
#include "navidog/olap_workbench.hpp"
#include "navidog/database_tools.hpp"
#include "table_design_internal.hpp"
#include <QJsonDocument>

namespace navidog {
namespace {
using K=DatabaseKind;
using design::fail;

struct Signature {
    QString name, database, types;
    QStringList arguments;
    int begin=0, end=0;
};

Signature signature(const QString& input,K kind,bool definition) {
    const auto tokens=design::tokens(input,kind);
    int start=0;
    if (definition) {
        if (tokens.isEmpty() || tokens.front().text.toUpper()!="CREATE") fail("请输入原生 CREATE FUNCTION。");
        while (start<tokens.size() && tokens[start].text.toUpper()!="FUNCTION") ++start;
        ++start;
    }
    if (start>=tokens.size() || (tokens[start].kind!=sql::TokenKind::Word && tokens[start].kind!=sql::TokenKind::Identifier))
        fail("函数签名不完整。");
    Signature found;
    found.begin=tokens[start].begin;
    found.name=design::unquote(tokens[start++].text);
    if (start+1<tokens.size() && tokens[start].text==".") {
        found.database=found.name;
        found.name=design::unquote(tokens[start+1].text);
        start+=2;
    }
    if (start>=tokens.size() || tokens[start].text!="(") fail("函数签名缺少参数类型。");
    found.end=tokens[start-1].end;
    const auto begin=tokens[start].end;
    int parens=1, angles=0, offset=begin;
    for (int i=start+1;i<tokens.size();++i) {
        const auto& token=tokens[i];
        if (token.kind==sql::TokenKind::Comment || token.text==";") fail("参数类型不是有效签名。");
        if (token.text=="(") ++parens;
        else if (token.text=="<") ++angles;
        else if (token.text==">" || token.text==">>") angles-=token.text.size();
        else if (token.text==")" && --parens==0) {
            if (angles) fail("参数类型括号不匹配。");
            auto argument=design::slice(input,offset,token.begin).trimmed();
            if (!argument.isEmpty()) found.arguments<<argument;
            found.types=found.arguments.join(", ");
            if (!definition && i+1!=tokens.size()) fail("参数类型后有额外内容。");
            return found;
        } else if (token.text=="," && parens==1 && !angles) {
            found.arguments<<design::slice(input,offset,token.begin).trimmed();
            offset=token.end;
        }
    }
    fail("函数签名括号未闭合。");
}

QString qualified(const ConnectionProfile& p,const CatalogNode& node) {
    if (node.database.isEmpty() || isSystemCatalogNode(p.driver,node)) fail("请选择用户数据库中的函数。");
    return olapName(p,node);
}

QString exactSignature(const ConnectionProfile& p,const CatalogNode& node) {
    const auto found=signature(quoteIdentifier(node.object,p.driver)+"("+node.detail+")",p.driver,false);
    return qualified(p,node)+"("+found.types+")";
}
}

bool usesOlapRoutines(DatabaseKind kind) {
    return kind==DatabaseKind::Doris || kind==DatabaseKind::StarRocks;
}

CatalogResult loadOlapRoutines(Database& db,const ConnectionProfile& p,const CatalogNode& folder,const Cancellation& cancel) {
    CatalogResult out;
    if (folder.database.isEmpty()) return out;
    try {
        const auto query=design::read(db,"SHOW FULL FUNCTIONS FROM "+quoteIdentifier(folder.database,p.driver),cancel);
        for (const auto& row:query.rows) {
            const auto found=signature(row.value(0).toString(),p.driver,false);
            auto node=folder;
            node.kind="function";
            node.object=node.name=found.name;
            node.detail=found.types;
            node.key=row.value(0).toString();
            node.expandable=false;
            node.tableProperties["olapFunctionType"]=row.value(2).toString();
            out.nodes<<node;
        }
    } catch(const std::exception& error) {
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(error.what());
    }
    return out;
}

QString olapRoutineTemplate(const ConnectionProfile& p,const CatalogNode& node) {
    if (p.driver==K::StarRocks)
        return "CREATE FUNCTION "+qualified(p,node)+"(BIGINT) RETURNS BIGINT\n"
            "PROPERTIES ('type' = 'StarrocksJar', 'file' = '', 'symbol' = '');";
    return "CREATE ALIAS FUNCTION "+qualified(p,node)+"(BIGINT) WITH PARAMETER(value) AS ABS(value);";
}

QString olapRoutineDrop(const ConnectionProfile& p,const CatalogNode& node) {
    if (node.key.isEmpty()) fail("请从目录选择原有函数签名。");
    return "DROP FUNCTION "+exactSignature(p,node);
}

QString rewriteOlapRoutine(const QString& input,const ConnectionProfile& p,const CatalogNode& node) {
    const auto found=signature(input,p.driver,true);
    const auto parts=sql::splitStatements(input.toStdString(),scriptDialect(p.driver));
    if (parts.size()!=1 || (!found.database.isEmpty() && found.database!=node.database))
        fail("请填写当前数据库中的单条函数定义。");
    const auto ts=design::tokens(input,p.driver);
    if (ts.size()<3 || std::any_of(ts.cbegin(),ts.cend(),[&](const auto& token) {
            return token.begin<found.begin && token.text.toUpper()=="GLOBAL";
        })) fail("当前入口只编辑数据库内函数。");
    auto bytes=input.toUtf8();
    bytes.replace(found.begin,found.end-found.begin,qualified(p,node).toUtf8());
    return QString::fromUtf8(bytes).trimmed();
}

SourceDefinition readOlapRoutine(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel) {
    if (node.key.isEmpty()) fail("请从目录选择函数签名。");
    SourceDefinition out;
    out.node=node;
    if (p.driver==K::StarRocks) {
        const auto rows=design::read(db,"SHOW FULL FUNCTIONS FROM "+quoteIdentifier(node.database,p.driver),cancel);
        for (const auto& row:rows.rows) {
            if (row.value(0).toString()!=node.key) continue;
            const auto properties=QJsonDocument::fromJson(row.value(4).toString().toUtf8());
            if (!properties.isObject()) fail("函数属性目录未返回完整定义。");
            const auto options=properties.object();
            const auto mode=row.value(2).toString().toUpper();
            QStringList clauses;
            auto path=options.value("object_file").toString();
            if (path.isEmpty()) path=options.value("file").toString();
            const auto symbol=options.value("symbol").toString();
            if (!path.isEmpty() && !symbol.isEmpty()) {
                clauses<<"'type' = 'StarrocksJar'"<<"'file' = "+olapString(path)<<"'symbol' = "+olapString(symbol);
                for (const auto& key:{"isolation","md5"}) {
                    const auto option=options.value(key).toString();
                    if (!option.isEmpty()) clauses<<olapString(key)+" = "+olapString(option);
                }
            }
            const bool scalar=mode=="SCALAR", aggregate=mode=="AGGREGATE", table=mode=="TABLE";
            if (clauses.isEmpty() || (!scalar && !aggregate && !table)) {
                out.creationContext["readOnlyDefinition"]=true;
                out.sql="-- "+node.key+" RETURNS "+row.value(1).toString()+"\n-- "+row.value(4).toString();
            } else {
                const auto prefix=aggregate?"AGGREGATE ":table?"TABLE ":"";
                out.sql="CREATE "+QString(prefix)+"FUNCTION "+exactSignature(p,node)+" RETURNS "+
                    row.value(1).toString()+"\nPROPERTIES ("+clauses.join(", ")+");";
            }
            break;
        }
    } else {
        const auto database=quoteIdentifier(node.database,p.driver);
        const auto result=design::read(db,"SHOW CREATE FUNCTION "+exactSignature(p,node).mid(database.size()+1)+" FROM "+database,cancel);
        if (result.rows.size()!=1) fail("未读取到唯一函数定义。");
        out.sql=result.rows.front().value(1).toString();
    }
    if (out.sql.trimmed().isEmpty()) fail("服务器未返回完整函数定义。");
    out.exists=true;
    out.creationContext["olapDriver"]=int(p.driver);
    const auto types=signature(quoteIdentifier(node.object,p.driver)+"("+node.detail+")",p.driver,false).arguments;
    for (qsizetype i=0;i<types.size();++i) {
        CatalogNode parameter;
        parameter.kind="parameter";
        parameter.name="arg"+QString::number(i+1);
        parameter.detail=types[i];
        out.parameters<<parameter;
    }
    return out;
}

QString olapRoutineCall(const SourceDefinition& source) {
    const auto kind=DatabaseKind(source.creationContext.value("olapDriver").toInt(int(DatabaseKind::Doris)));
    auto args=signature(quoteIdentifier(source.node.object,kind)+"("+source.node.detail+")",kind,false).arguments;
    for (auto& arg:args) arg="CAST(NULL AS "+arg+")";
    const auto call=quoteIdentifier(source.node.database,kind)+"."+quoteIdentifier(source.node.object,kind)+"("+args.join(", ")+")";
    if (kind==K::StarRocks && source.node.tableProperties.value("olapFunctionType").toString().compare("TABLE",Qt::CaseInsensitive)==0)
        return "SELECT * FROM TABLE("+call+");";
    return "SELECT "+call+";";
}

SourceDesignResult applyOlapRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& node,
                                  const QString& input,bool remove,const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    bool dropped=false,created=false;
    std::unique_ptr<Database> db;
    try {
        if (p.readOnly || p.http.enabled) fail("函数变更需要可写的原生会话。");
        auto sql=remove?QString{}:rewriteOlapRoutine(input,p,node);
        const bool starRocks=p.driver==K::StarRocks;
        if (starRocks && !remove) {
            const QRegularExpression create(R"(^CREATE(?:\s+OR\s+REPLACE)?\b)",QRegularExpression::CaseInsensitiveOption);
            const auto prefix=create.match(sql);
            if (!prefix.hasMatch()) fail("请输入原生 CREATE FUNCTION。");
            sql.replace(0,prefix.capturedLength(),before.exists?"CREATE OR REPLACE":"CREATE");
        }
        auto target=node;
        if (!remove) {
            target.detail=signature(sql,p.driver,true).types;
            target.key=node.object+"("+target.detail+")";
        }
        if (before.exists && !remove && (target.detail.compare(before.node.detail,Qt::CaseInsensitive)!=0 || target.object!=before.node.object))
            fail("要改变参数类型或名称，请创建新的函数重载。");
        if (before.exists && !remove && starRocks && before.creationContext.value("readOnlyDefinition").toBool())
            fail("目录中的外部函数属性不完整，请使用原始部署脚本修改。");
        if (before.exists && !remove && !starRocks && !before.sql.startsWith("CREATE ALIAS FUNCTION",Qt::CaseInsensitive))
            fail("现有外部函数由服务器部署流程管理。工作台可原位更新 SQL 别名函数。");
        auto scoped=p;
        scoped.database=node.database;
        scoped.advanced.initialSql.clear();
        db=connectDatabase(scoped);
        if (before.exists) {
            const auto live=readOlapRoutine(*db,scoped,before.node,cancel);
            if (live.sql!=before.sql) fail("函数已发生变更，请重新读取。");
            if (remove || !starRocks) {
                design::read(*db,olapRoutineDrop(scoped,before.node),cancel);
                dropped=true;
            }
        }
        if (!remove) {
            design::read(*db,sql,cancel);
            created=true;
            result.definition=readOlapRoutine(*db,scoped,target,cancel);
        }
        result.applied=true;
        result.deleted=remove;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        if (dropped && !created && !remove && db) {
            try {
                design::read(*db,before.sql,cancellation());
                result.restored=true;
            } catch (...) { result.partial=true; }
        } else result.partial=created || dropped;
    }
    return result;
}
}
