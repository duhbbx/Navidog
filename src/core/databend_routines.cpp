#include "navidog/databend_routines.hpp"
#include "navidog/database_sql.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>
#include <algorithm>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
QString q(QString name) {
    if(name.isEmpty() || name.contains(QChar(0)) || name.size()>1024) fail("例程名称无效");
    return '`'+name.replace("`","``")+'`';
}
QString lit(QString value) {
    if(value.contains(QChar(0))) fail("例程定义包含空字符");
    return "'"+value.replace("\\","\\\\").replace("'","''")+"'";
}
QueryResult run(Database& db, const QString& sql, const Cancellation& c, int rows=1000) {
    if(c->load()) fail("操作已停止");
    const auto r=db.executeDefinition(sql,{rows,4*1024*1024,1024*1024},c);
    if(r.cancelled || c->load()) fail("操作已停止");
    if(!r.error.isEmpty()) fail(r.error);
    if(r.truncated || r.cellTruncated) fail("例程目录或源码超过完整读取上限");
    return r;
}
struct Tokens {
    QByteArray bytes; QVector<sql::Token> values;
    explicit Tokens(const QString& text):bytes(text.toUtf8()) {
        const auto r=sql::lex(bytes.toStdString(),sql::Dialect::Databend);
        if(!r.diagnostics.empty()) fail(QString::fromStdString(r.diagnostics[0].message));
        for(const auto t:r.tokens) if(t.kind!=sql::TokenKind::Comment) values<<t;
    }
    QString text(int i) const { return i<0 || i>=values.size()?QString{}:QString::fromUtf8(bytes.mid(values[i].begin,values[i].end-values[i].begin)); }
    bool word(int i,const char* s) const { return i>=0 && i<values.size() && values[i].kind==sql::TokenKind::Word && text(i).compare(QLatin1String(s),Qt::CaseInsensitive)==0; }
    QString name(int i) const {
        if(i<0 || i>=values.size()) fail("例程名称不完整");
        const auto s=text(i);
        if(values[i].kind==sql::TokenKind::Identifier) return s.mid(1,s.size()-2).replace(s.left(1)+s.left(1),s.left(1));
        if(values[i].kind!=sql::TokenKind::Word) fail("例程名称无效");
        return s.toLower();
    }
};
QStringList list(const QString& text) {
    const Tokens t(text); if(t.text(0)!="(") fail("例程参数签名不完整");
    QStringList out; int start=1,depth=0;
    for(int i=1;i<t.values.size();++i) {
        if(t.text(i)=="(") ++depth;
        else if(t.text(i)==")") {
            if(!depth) { if(i>start) out<<QString::fromUtf8(t.bytes.mid(t.values[start].begin,t.values[i-1].end-t.values[start].begin)); if(i!=t.values.size()-1) fail("例程签名存在多余内容"); return out; }
            --depth;
        }
        if(t.text(i)=="," && !depth) { if(i==start) fail("例程参数不完整"); out<<QString::fromUtf8(t.bytes.mid(t.values[start].begin,t.values[i-1].end-t.values[start].begin)); start=i+1; }
    }
    fail("例程参数列表未闭合");
}
struct Header { QString kind,name; QStringList types; int begin=0,end=0,operationEnd=0; };
Header header(const QString& input) {
    const Tokens t(input); if(!t.word(0,"CREATE") && !t.word(0,"ALTER")) fail("需要完整的 CREATE FUNCTION / PROCEDURE 定义");
    int at=1; if(t.word(at,"OR") && t.word(at+1,"REPLACE")) at+=2;
    Header h; h.operationEnd=t.values.value(at-1).end;
    if(t.word(at,"FUNCTION")) h.kind="function"; else if(t.word(at,"PROCEDURE")) h.kind="procedure"; else fail("例程定义类型不匹配");
    h.begin=t.values.value(++at).begin; h.name=t.name(at); h.end=t.values[at].end;
    if(t.text(at+1)==".") fail("Databend 例程属于租户，不使用数据库或 Schema 前缀");
    if(h.kind=="procedure") {
        const int open=++at; if(t.text(open)!="(") fail("过程参数列表不完整"); int depth=0,close=-1;
        for(;at<t.values.size();++at) { if(t.text(at)=="(") ++depth; else if(t.text(at)==")" && --depth==0) { close=at; break; } }
        if(close<0) fail("过程参数列表未闭合");
        for(const auto& parameter:list(QString::fromUtf8(t.bytes.mid(t.values[open].begin,t.values[close].end-t.values[open].begin)))) {
            const Tokens arg(parameter); arg.name(0); if(arg.values.size()<2) fail("过程参数缺少类型");
            h.types<<QString::fromUtf8(arg.bytes.mid(arg.values[1].begin));
        }
    }
    std::string error; if(!sql::isSingleStatement(t.bytes.toStdString(),sql::Dialect::Databend,error)) fail(QString::fromStdString(error));
    return h;
}
QString signature(const QStringList& types) { return "("+types.join(", ")+")"; }
QString normalized(const QString& text) {
    const Tokens t(text); QStringList out;
    const QMap<QString,QString> aliases{{"INT","INT32"},{"INTEGER","INT32"},{"BIGINT","INT64"},{"SMALLINT","INT16"},{"TINYINT","INT8"},{"VARCHAR","STRING"},{"TEXT","STRING"},{"DOUBLE","FLOAT64"},{"FLOAT","FLOAT32"}};
    for(int i=0;i<t.values.size();++i) { const auto word=t.text(i).toUpper(); out<<aliases.value(word,word); }
    return out.join(' ');
}
QString procedureSignature(const QString& text) {
    const Tokens t(text); int open=-1,depth=0;
    for(int i=0;i<t.values.size();++i) {
        if(t.text(i)=="(") { if(!depth) open=i; ++depth; }
        else if(t.text(i)==")" && --depth==0 && open>=0) return QString::fromUtf8(t.bytes.mid(t.values[open].begin,t.values[i].end-t.values[open].begin));
    }
    fail("服务器未返回完整过程签名");
}
void parameter(SourceDefinition& d,const QString& name,const QString& type,const QString& mode="IN") {
    auto n=d.node; n.kind="parameter"; n.name=name; n.detail=mode+" "+type; n.expandable=false; d.parameters<<n;
}
QString bodyLiteral(const QString& body) {
    // Databend requires its untagged code-string delimiter. Never truncate a body.
    if(body.contains("$$")) fail("过程主体含有无法完整回写的 $$，当前定义仅供查看");
    return "$$\n"+body+"\n$$";
}
using Grants=QVector<QPair<QString,QString>>;
Grants grants(Database& db,const SourceDefinition& d,const Cancellation& c) {
    const auto rows=run(db,"SHOW GRANTS ON PROCEDURE "+q(d.node.object)+d.node.tableProperties["databendSignature"].toString(),c);
    Grants out; int owners=0;
    for(const auto& row:rows.rows) {
        const auto privilege=row.value(0).toString();
        if(row.value(2).toString()!=d.node.key || row.value(3).toString()!="ROLE" || (privilege!="OWNERSHIP" && privilege!="ACCESS PROCEDURE")) fail("无法完整保留此过程的权限，已取消替换");
        owners+=privilege=="OWNERSHIP"; out<<qMakePair(privilege,row.value(4).toString());
    }
    if(owners!=1) fail("无法确认过程所有者，已取消替换"); return out;
}
void restoreGrants(Database& db,const SourceDefinition& d,const Grants& original,const Cancellation& c) {
    const auto target=q(d.node.object)+d.node.tableProperties["databendSignature"].toString();
    for(const auto& grant:original) if(grant.first!="OWNERSHIP") run(db,"GRANT ACCESS PROCEDURE ON PROCEDURE "+target+" TO ROLE "+q(grant.second),c);
    const auto current=grants(db,d,c);
    for(const auto& grant:original) if(grant.first=="OWNERSHIP" && !current.contains(grant)) run(db,"GRANT OWNERSHIP ON PROCEDURE "+target+" TO ROLE "+q(grant.second),c);
    auto sorted=[](Grants values) { std::sort(values.begin(),values.end()); return values; };
    if(sorted(grants(db,d,c))!=sorted(original)) fail("过程替换后的权限与原定义不一致");
}
} // namespace

SourceDefinition readDatabendRoutine(Database& db,const ConnectionProfile&,const CatalogNode& requested,const Cancellation& c) {
    SourceDefinition d; d.node=requested; d.exists=true;
    if(requested.kind=="function") {
        const auto rows=run(db,"SELECT name,is_aggregate,description,arguments,language,definition,created_on,update_on FROM system.user_functions WHERE name="+lit(requested.object),c,2);
        if(rows.rows.size()!=1) fail("函数不存在或身份不唯一"); const auto& row=rows.rows[0];
        d.node.key=row[6].toString(); if(!requested.key.isEmpty() && requested.key!=d.node.key) fail("函数已删除后重建，请刷新目录");
        d.creationContext={{"language",row[4].toString()},{"comment",row[2].toString()},{"created",row[6].toString()},{"altered",row[7].toString()},{"scope","租户"}};
        const auto args=QJsonDocument::fromJson(row[3].toString().toUtf8());
        if(!args.isObject() || !args.object().value("parameters").isArray()) {
            d.creationContext["readOnlyDefinition"]=true; d.creationContext["readOnlyReason"]="外部语言例程需要维护部署、类型和运行环境；此页仅显示服务器定义。";
        } else for(const auto& arg:args.object().value("parameters").toArray()) { if(!arg.isString()) fail("函数参数元数据不完整"); parameter(d,arg.toString(),"表达式"); }
        if(row[4].toString()!="SQL" || row[1].toBool()) { d.creationContext["readOnlyDefinition"]=true; d.creationContext["readOnlyReason"]="当前仅支持 SQL lambda 定义编辑，外部语言与聚合函数仅供查看。"; }
        d.sql="CREATE FUNCTION "+q(requested.object)+" AS "+row[5].toString()+"\nDESC="+lit(row[2].toString())+";";
        if(!d.creationContext["readOnlyDefinition"].toBool()) { const auto h=header(d.sql); if(h.name!=requested.object) fail("函数定义与目录不一致"); }
        return d;
    }
    if(!requested.key.isEmpty() && !QRegularExpression("^[1-9][0-9]{0,19}$").match(requested.key).hasMatch()) fail("过程 ID 无效");
    const auto rows=run(db,"SELECT name,procedure_id,arguments,comment,created_on FROM system.procedures WHERE name="+lit(requested.object)+(requested.key.isEmpty()?QString{}:" AND procedure_id="+requested.key),c);
    QVector<QVariant> selected; QString selectedSignature;
    for(const auto& row:rows.rows) {
        const auto sig=procedureSignature(row[2].toString()); const auto wanted=requested.tableProperties.value("databendSignature").toString();
        if(!wanted.isEmpty() && normalized(wanted)!=normalized(sig)) continue;
        if(!selected.isEmpty()) fail("此过程存在多个重载，请选择完整签名"); selected=row; selectedSignature=sig;
    }
    if(selected.isEmpty()) fail("过程不存在或 ID / 签名已变化，请刷新目录");
    d.node.key=selected[1].toString(); d.node.detail=selectedSignature; d.node.tableProperties["databendSignature"]=selectedSignature;
    QMap<QString,QString> attributes;
    for(const auto& row:run(db,"DESC PROCEDURE "+q(requested.object)+selectedSignature,c,32).rows) attributes[row[0].toString()]=row[1].toString();
    if(attributes["language"]!="SQL" || !attributes.contains("body")) fail("未能完整读取 SQL 过程定义");
    const auto names=list(attributes["signature"]),types=list(selectedSignature),returns=list(attributes["returns"]);
    if(names.size()!=types.size() || returns.size()!=1) fail("此过程的返回列或参数无法完整还原，不能用不完整定义覆盖");
    QStringList args;
    for(int i=0;i<names.size();++i) { const Tokens name(names[i]); if(name.values.size()!=1) fail("过程参数名不完整"); const auto value=name.name(0); parameter(d,value,types[i]); args<<q(value)+" "+types[i]; }
    parameter(d,"RETURN",returns[0],"RETURN");
    d.creationContext={{"language","SQL"},{"comment",selected[3].toString()},{"created",selected[4].toString()},{"scope","租户"},{"signature",selectedSignature}};
    d.sql="CREATE PROCEDURE "+q(requested.object)+"("+args.join(", ")+")\nRETURNS "+returns[0]+"\nLANGUAGE SQL\nCOMMENT="+lit(selected[3].toString())+"\nAS "+bodyLiteral(attributes["body"])+";";
    return d;
}
CatalogResult loadDatabendRoutines(Database& db,const ConnectionProfile& p,const CatalogNode& folder,const Cancellation& c) {
    CatalogResult out;
    if(isRoutineObject(folder.kind)) { auto n=folder; n.kind="parameters"; n.name="参数"; n.tableProperties["routineKind"]=folder.kind; out.nodes<<n; return out; }
    if(folder.kind=="parameters") { auto n=folder; n.kind=folder.tableProperties.value("routineKind","function").toString(); out.nodes=readDatabendRoutine(db,p,n,c).parameters; return out; }
    const bool proc=folder.kind=="procedures";
    const auto sql=proc?QString("SELECT name,procedure_id,arguments,comment FROM system.procedures ORDER BY name,procedure_id"):QString("SELECT name,created_on,language,description FROM system.user_functions ORDER BY name");
    for(const auto& row:run(db,sql,c).rows) {
        auto n=folder; n.kind=proc?"procedure":"function"; n.object=n.name=row[0].toString(); n.key=row[1].toString(); n.detail=proc?procedureSignature(row[2].toString()):row[2].toString(); n.comment=row[3].toString(); n.expandable=true; n.tableProperties["routineKind"]=n.kind;
        if(proc) n.tableProperties["databendSignature"]=n.detail; out.nodes<<n;
    }
    return out;
}
QString databendRoutineTemplate(const CatalogNode& n) {
    return n.kind=="function"?"CREATE FUNCTION "+q(n.object)+" AS (p_value) -> p_value;":"CREATE PROCEDURE "+q(n.object)+"(p_value Int32)\nRETURNS Int32\nLANGUAGE SQL\nAS $$\nBEGIN\n    RETURN p_value;\nEND;\n$$;";
}
QString databendRoutineDropSql(const CatalogNode& n) {
    if(n.key.isEmpty()) fail("删除例程需要精确身份，请刷新目录");
    return "DROP "+n.kind.toUpper()+" "+q(n.object)+(n.kind=="procedure"?signature(list(n.tableProperties["databendSignature"].toString())):QString{});
}
QString databendRoutineCallSql(const SourceDefinition& d) {
    QStringList args; for(const auto& arg:d.parameters) if(arg.detail.startsWith("IN ")) args<<(d.node.kind=="function"?QString("NULL"):"CAST(NULL AS "+arg.detail.mid(3)+")");
    return QString(d.node.kind=="function"?"SELECT ":"CALL PROCEDURE ")+q(d.node.object)+"("+args.join(", ")+");";
}
QString rewriteDatabendRoutine(const QString& input,const CatalogNode& n) {
    const auto h=header(input); auto bytes=input.toUtf8(); bytes.replace(h.begin,h.end-h.begin,q(n.object).toUtf8()); return QString::fromUtf8(bytes);
}
SourceDesignResult applyDatabendRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& requested,const QString& input,bool remove,const Cancellation& c) {
    SourceDesignResult out; out.definition=before; std::unique_ptr<Database> db; bool attempted=false,changed=false; Grants original;
    try {
        if(p.readOnly || p.http.enabled) fail("修改例程需要可写的直连或 SSH 连接");
        if(remove && !before.exists) fail("例程尚未创建");
        if(before.creationContext["readOnlyDefinition"].toBool() && !remove) fail(before.creationContext["readOnlyReason"].toString());
        if(input.contains(QChar(0)) || input.toUtf8().size()>4*1024*1024) fail("例程定义无效或超过 4 MB");
        QString statement; auto wanted=requested;
        if(!remove) {
            const auto h=header(input); if(h.kind!=requested.kind || h.name!=requested.object) fail("定义名称或类型与当前例程不一致");
            if(h.kind=="procedure") { wanted.tableProperties["databendSignature"]=signature(h.types); if(before.exists && normalized(signature(h.types))!=normalized(before.node.tableProperties["databendSignature"].toString())) fail("已有过程的参数签名不能改变，请新建重载"); }
            auto bytes=rewriteDatabendRoutine(input,requested).toUtf8(); const auto rewritten=header(QString::fromUtf8(bytes));
            bytes.replace(0,rewritten.operationEnd,before.exists?(h.kind=="function"?"ALTER":"CREATE OR REPLACE"):"CREATE"); statement=QString::fromUtf8(bytes);
        }
        db=connectDatabase(p);
        if(before.exists) { const auto fresh=readDatabendRoutine(*db,p,before.node,c); if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext) fail("例程已被其他会话修改，请重新读取后核对"); if(requested.kind=="procedure" && !remove) original=grants(*db,fresh,c); }
        attempted=true; run(*db,remove?databendRoutineDropSql(before.node):statement,c); changed=true;
        if(!remove) { wanted.key.clear(); out.definition=readDatabendRoutine(*db,p,wanted,c); if(before.exists && requested.kind=="procedure") restoreGrants(*db,out.definition,original,c); }
        out.applied=true; out.deleted=remove; out.definition.exists=!remove;
    } catch(const std::exception& e) {
        out.error=QString::fromUtf8(e.what()); out.cancelled=c->load(); out.partial=changed || (attempted && (!db || !db->healthy() || out.cancelled));
        if(attempted && before.exists && requested.kind=="procedure" && !remove) {
            try {
                if(!db || !db->healthy()) db=connectDatabase(p);
                auto old=before.node; old.key.clear(); auto actual=readDatabendRoutine(*db,p,old,cancellation());
                if(actual.sql!=before.sql || actual.node.key!=before.node.key) { auto sql=before.sql; sql.replace(0,6,"CREATE OR REPLACE"); run(*db,sql,cancellation()); actual=readDatabendRoutine(*db,p,old,cancellation()); restoreGrants(*db,actual,original,cancellation()); out.definition=actual; out.restored=true; out.partial=true; out.warning="原定义和权限已恢复；服务器分配了新 ID，请从导航树重新打开。"; }
                else { out.partial=false; out.restored=true; }
            } catch(const std::exception& recovery) { out.partial=true; out.warning="无法确认原过程完整保留："+QString::fromUtf8(recovery.what()); }
        }
    }
    return out;
}
} // namespace navidog
