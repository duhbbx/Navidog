#include "quesail/standard_routines.hpp"
#include "quesail/database_sql.hpp"
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <stdexcept>
namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& message){throw std::runtime_error(message.toStdString());}
QString q(QString s){if(s.isEmpty() || s.contains(QChar(0)) || s.size()>1024)fail("例程标识符无效");return '"'+s.replace("\"","\"\"")+'"';}
QString lit(QString s){if(s.contains(QChar(0)))fail("例程标识符无效");return "'"+s.replace("'","''")+"'";}
QString qualified(const CatalogNode& n){return q(n.schema)+"."+q(n.object);}
QueryResult run(Database& db,const QString& sql,const Cancellation& c,int rows=1000){
    if(c->load())fail("操作已停止");const auto r=db.executeDefinition(sql,{rows,4*1024*1024,1024*1024},c);
    if(r.cancelled || c->load())fail("操作已停止");if(!r.error.isEmpty())fail(r.error);if(r.truncated || r.cellTruncated)fail("例程目录或定义超过完整读取上限");return r;
}
struct Tokens {
    QByteArray bytes;QVector<sql::Token> values;
    explicit Tokens(const QString& s):bytes(s.toUtf8()){
        const auto parsed=sql::lex(bytes.toStdString(),sql::Dialect::PostgreSQL);if(!parsed.diagnostics.empty())fail(QString::fromStdString(parsed.diagnostics.front().message));
        for(auto t:parsed.tokens)if(t.kind!=sql::TokenKind::Comment)values<<t;
    }
    QString text(int i)const{return i<0 || i>=values.size()?QString{}:QString::fromUtf8(bytes.mid(values[i].begin,values[i].end-values[i].begin));}
    bool word(int i,const char* s)const{return i>=0 && i<values.size() && values[i].kind==sql::TokenKind::Word && text(i).compare(QLatin1String(s),Qt::CaseInsensitive)==0;}
    QString identifier(int i)const{if(i<0 || i>=values.size())fail("例程名称不完整");auto s=text(i);if(values[i].kind==sql::TokenKind::Identifier)return s.mid(1,s.size()-2).replace("\"\"","\"");if(values[i].kind!=sql::TokenKind::Word)fail("例程名称无效");return s.toUpper();}
};
struct Header {QString kind,name,schema;int begin=0,end=0,body=-1;QVector<CatalogNode> parameters;QString returnType;};
Header header(const Tokens& t){
    if(!t.word(0,"CREATE") || (!t.word(1,"FUNCTION") && !t.word(1,"PROCEDURE")))fail("需要完整的 CREATE FUNCTION / PROCEDURE 定义");
    Header h;h.kind=t.word(1,"FUNCTION")?"function":"procedure";int i=2;h.begin=t.values.value(i).begin;h.name=t.identifier(i);h.end=t.values[i].end;
    if(t.text(i+1)=="."){h.schema=h.name;i+=2;h.name=t.identifier(i);h.end=t.values[i].end;}
    if(t.text(++i)!="(")fail("例程参数列表不完整");int start=++i,depth=0,close=-1;
    const auto parameter=[&](int end){if(start>=end)return;int at=start;QString mode="IN";
        if(t.word(at,"IN") || t.word(at,"OUT") || t.word(at,"INOUT"))mode=t.text(at++).toUpper();
        CatalogNode n;n.kind="parameter";
        const QSet<QString> builtins{"INTEGER","INT","SMALLINT","BIGINT","TINYINT","BOOLEAN","REAL","FLOAT","DOUBLE","DECIMAL","NUMERIC","CHAR","CHARACTER","VARCHAR","BINARY","VARBINARY","BLOB","CLOB","DATE","TIME","TIMESTAMP","INTERVAL"};
        if(at+1>=end || t.text(at+1)=="." || t.text(at+1)=="(" || (t.values[at].kind==sql::TokenKind::Word && builtins.contains(t.text(at).toUpper())))n.name="arg_"+QString::number(h.parameters.size()+1);
        else n.name=t.identifier(at++);
        if(at>=end)fail("例程参数类型不完整");
        n.detail=mode+" "+QString::fromUtf8(t.bytes.mid(t.values[at].begin,t.values[end-1].end-t.values[at].begin));h.parameters<<n;
    };
    for(;i<t.values.size();++i){if(t.text(i)=="(")++depth;else if(t.text(i)==")"){if(!depth){parameter(i);close=i;break;}--depth;}else if(t.text(i)=="," && !depth){parameter(i);start=i+1;}}
    if(close<0)fail("例程参数列表未闭合");
    int returns=-1,returnEnd=-1;depth=0;
    for(i=close+1;i<t.values.size();++i){
        if(t.text(i)=="(")++depth;else if(t.text(i)==")")--depth;if(depth)continue;
        if(t.word(i,"RETURNS") && !t.word(i+1,"NULL")){returns=i+1;continue;}
        if(returns>=0 && returnEnd<0 && (t.word(i,"LANGUAGE") || t.word(i,"SPECIFIC") || t.word(i,"DETERMINISTIC") || t.word(i,"NOT") || t.word(i,"CONTAINS") || t.word(i,"READS") || t.word(i,"NO") || t.word(i,"CALLED")))returnEnd=i;
        if(t.word(i,"BEGIN") || t.word(i,"RETURN") || t.word(i,"EXTERNAL")){h.body=i;if(returnEnd<0)returnEnd=i;break;}
    }
    if(returns>=0 && returnEnd>returns)h.returnType=QString::fromUtf8(t.bytes.mid(t.values[returns].begin,t.values[returnEnd-1].end-t.values[returns].begin));
    if(h.body<0)fail("例程缺少 SQL 主体或 EXTERNAL NAME 绑定");return h;
}
QString canonicalPrefix(const Tokens& t,const Header& h){QStringList parts;for(int i=0;i<h.body;++i){auto s=t.text(i);if(t.values[i].kind==sql::TokenKind::Word)s=s.toUpper();else if(t.values[i].kind==sql::TokenKind::Identifier)s=s.mid(1,s.size()-2).replace("\"\"","\"");parts<<s;}return parts.join(QChar(0x1f));}
void singleDefinition(const Tokens& t,const Header& h){
    if(!t.word(h.body,"BEGIN")){for(int i=h.body;i<t.values.size();++i)if(t.text(i)==";" && i!=t.values.size()-1)fail("一次只保存一个例程定义");return;}
    QStringList blocks;bool ended=false;
    for(int i=h.body;i<t.values.size();++i){if(ended){if(t.text(i)!=";")fail("一次只保存一个例程定义");continue;}
        if(t.word(i,"BEGIN") || t.word(i,"CASE"))blocks<<t.text(i).toUpper();
        else if(t.word(i,"END")){if(t.word(i+1,"IF") || t.word(i+1,"WHILE") || t.word(i+1,"LOOP") || t.word(i+1,"FOR") || t.word(i+1,"REPEAT")){++i;continue;}if(blocks.isEmpty())fail("例程块结构不完整");blocks.removeLast();if(t.word(i+1,"CASE"))++i;ended=blocks.isEmpty();}
    }
    if(!ended)fail("例程缺少 END");
}
QString derbyDefinition(const QVector<QVariant>& row,const CatalogNode& n){
    const auto info=row[4].toString();const Tokens t(info);int depth=0,open=-1,args=-1;
    for(int i=0;i<t.values.size();++i){if(!depth && (t.word(i,"RETURNS") || t.word(i,"LANGUAGE")))break;if(t.text(i)=="("){if(!depth)open=i;++depth;}else if(t.text(i)==")" && --depth==0)args=open;}
    if(args<0 || t.values.isEmpty() || row[3].toString().isEmpty())fail("Derby 未返回完整 Java 例程绑定");
    const auto offset=t.values[args].begin;const auto method=QString::fromUtf8(t.bytes.left(offset)).trimmed();if(method.isEmpty())fail("Derby 未返回 Java 方法名");
    return "CREATE "+n.kind.toUpper()+" "+qualified(n)+QString::fromUtf8(t.bytes.mid(offset))+"\nEXTERNAL NAME "+lit(row[3].toString()+"."+method);
}
QString hsqlPredicate(const CatalogNode& n,bool exact){return "r.SPECIFIC_SCHEMA="+lit(n.schema)+" AND r.ROUTINE_TYPE="+lit(n.kind=="procedure"?"PROCEDURE":"FUNCTION")+(exact && !n.key.isEmpty()?" AND r.SPECIFIC_NAME="+lit(n.key):" AND r.ROUTINE_NAME="+lit(n.object));}
QueryResult definitions(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    if(p.driver==K::HsqlDb)return run(db,"SELECT r.SPECIFIC_NAME,r.ROUTINE_NAME,r.ROUTINE_DEFINITION,r.ROUTINE_BODY FROM INFORMATION_SCHEMA.ROUTINES r WHERE "+hsqlPredicate(n,true)+" ORDER BY r.SPECIFIC_NAME",c);
    return run(db,"SELECT a.ALIASID,a.ALIAS,a.SPECIFICNAME,a.JAVACLASSNAME,a.ALIASINFO,s.AUTHORIZATIONID FROM SYS.SYSALIASES a JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=a.SCHEMAID WHERE s.SCHEMANAME="+lit(n.schema)+" AND a.ALIASTYPE="+lit(n.kind=="function"?"F":"P")+" AND a.SYSTEMALIAS=false"+(n.key.isEmpty()?" AND a.ALIAS="+lit(n.object):" AND a.ALIASID="+lit(n.key))+" ORDER BY a.ALIAS",c);
}
QStringList derbyGrants(Database& db,const SourceDefinition& d,const Cancellation& c){
    const auto rows=run(db,"SELECT GRANTEE,GRANTOR,GRANTOPTION FROM SYS.SYSROUTINEPERMS WHERE ALIASID="+lit(d.node.key)+" ORDER BY GRANTEE,GRANTOR",c);QStringList out;
    for(const auto& row:rows.rows){if(row[2].toString()!="N" || row[1].toString()!=d.creationContext["owner"].toString())fail("此 Derby 例程授权无法完整保留，已取消重建");out<<"GRANT EXECUTE ON "+d.node.kind.toUpper()+" "+qualified(d.node)+" TO "+(row[0].toString()=="PUBLIC"?QString("PUBLIC"):q(row[0].toString()));}return out;
}
} // namespace
bool usesStandardRoutines(K k){return k==K::HsqlDb || k==K::Derby;}
QString standardRoutineTemplate(const ConnectionProfile& p,const CatalogNode& n){
    const auto name=qualified(n);
    if(p.driver==K::Derby)return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value INTEGER) RETURNS INTEGER\nLANGUAGE JAVA PARAMETER STYLE JAVA\nDETERMINISTIC NO SQL RETURNS NULL ON NULL INPUT\nEXTERNAL NAME 'java.lang.Math.abs'":"CREATE PROCEDURE "+name+"()\nLANGUAGE JAVA PARAMETER STYLE JAVA NO SQL\nEXTERNAL NAME 'java.lang.System.gc'";
    return n.kind=="function"?"CREATE FUNCTION "+name+"(IN p_value INTEGER) RETURNS INTEGER\nLANGUAGE SQL DETERMINISTIC CONTAINS SQL\nRETURN p_value":"CREATE PROCEDURE "+name+"(IN p_value INTEGER)\nLANGUAGE SQL\nBEGIN ATOMIC\n    DECLARE v_value INTEGER;\n    SET v_value=p_value;\nEND";
}
SourceDefinition readStandardRoutine(Database& db,const ConnectionProfile& p,const CatalogNode& requested,const Cancellation& c){
    SourceDefinition d;d.node=requested;const auto result=definitions(db,p,requested,c);if(result.rows.size()!=1)fail("例程不存在或无法唯一定位，请选择带有 SPECIFIC NAME 的对象");const auto& row=result.rows[0];
    if(row[1].toString()!=requested.object)fail("例程对象身份已变化，请刷新目录");d.exists=true;d.node.key=row[0].toString();
    if(p.driver==K::HsqlDb){d.sql=row[2].toString();d.creationContext={{"language",row[3].toString()},{"specificName",d.node.key}};}
    else {d.sql=derbyDefinition(row,d.node);d.creationContext={{"language","JAVA"},{"specificName",row[2].toString()},{"owner",row[5].toString()}};}
    if(d.sql.isEmpty())fail("无权读取完整例程定义");const Tokens t(d.sql);const auto h=header(t);if(h.kind!=requested.kind || h.name!=requested.object || (!h.schema.isEmpty() && h.schema!=requested.schema))fail("例程源码与目录身份不一致");
    d.parameters=h.parameters;QStringList types;for(auto& arg:d.parameters){arg.database=d.node.database;arg.schema=d.node.schema;arg.object=d.node.object;arg.key=d.node.key;if(!arg.detail.startsWith("OUT "))types<<arg.detail.mid(arg.detail.indexOf(' ')+1);}
    d.node.detail=types.join(", ");if(!h.returnType.isEmpty()){auto ret=d.node;ret.kind="parameter";ret.name="RETURN";ret.detail="RETURN "+h.returnType;d.parameters<<ret;d.creationContext["tableFunction"]=h.returnType.startsWith("TABLE",Qt::CaseInsensitive);}return d;
}
CatalogResult loadStandardRoutines(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    CatalogResult out;if(isRoutineObject(n.kind)){auto folder=n;folder.kind="parameters";folder.name="参数";folder.tableProperties["routineKind"]=n.kind;folder.expandable=true;out.nodes<<folder;return out;}
    if(n.kind=="parameters"){auto object=n;object.kind=n.tableProperties.value("routineKind","function").toString();out.nodes=readStandardRoutine(db,p,object,c).parameters;return out;}
    auto wanted=n;wanted.kind=n.kind=="procedures"?"procedure":"function";
    const auto sql=p.driver==K::HsqlDb?"SELECT r.SPECIFIC_NAME,r.ROUTINE_NAME FROM INFORMATION_SCHEMA.ROUTINES r WHERE r.SPECIFIC_SCHEMA="+lit(n.schema)+" AND r.ROUTINE_TYPE="+lit(wanted.kind.toUpper())+" ORDER BY r.ROUTINE_NAME,r.SPECIFIC_NAME":"SELECT a.ALIASID,a.ALIAS FROM SYS.SYSALIASES a JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=a.SCHEMAID WHERE s.SCHEMANAME="+lit(n.schema)+" AND a.ALIASTYPE="+lit(wanted.kind=="function"?"F":"P")+" AND a.SYSTEMALIAS=false ORDER BY a.ALIAS";
    for(const auto& row:run(db,sql,c).rows){auto object=wanted;object.key=row[0].toString();object.object=object.name=row[1].toString();object.expandable=true;object.tableProperties["routineKind"]=object.kind;out.nodes<<object;}return out;
}
QString rewriteStandardRoutine(const QString& text,const ConnectionProfile&,const CatalogNode& n){const Tokens t(text);const auto h=header(t);auto bytes=t.bytes;bytes.replace(h.begin,h.end-h.begin,qualified(n).toUtf8());return QString::fromUtf8(bytes);}
QString standardRoutineDropSql(const ConnectionProfile& p,const CatalogNode& n){
    if(p.driver==K::HsqlDb){if(n.key.isEmpty())fail("删除 HyperSQL 例程需要 SPECIFIC NAME，请刷新目录");return "DROP SPECIFIC ROUTINE "+q(n.schema)+"."+q(n.key)+" RESTRICT";}
    if(n.key.isEmpty())fail("删除 Derby 例程需要精确对象 ID，请刷新目录");
    return "DROP "+n.kind.toUpper()+" "+qualified(n);
}
QString standardRoutineChangeSql(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& n,const QString& input,bool remove){
    if(p.readOnly || p.http.enabled)fail("修改例程需要可写的直连或 SSH 连接");if(remove){if(!before.exists)fail("例程尚未创建");return standardRoutineDropSql(p,before.node);}
    if(input.contains(QChar(0)) || input.toUtf8().size()>4*1024*1024)fail("例程定义无效或超过 4 MB");const Tokens t(input);const auto h=header(t);
    if(h.kind!=n.kind || h.name!=n.object || (!h.schema.isEmpty() && h.schema!=n.schema))fail("定义中的名称、Schema 或类型与当前例程不一致");singleDefinition(t,h);
    if(before.exists && p.driver==K::HsqlDb){const Tokens previous(before.sql);const auto old=header(previous);if(canonicalPrefix(t,h)!=canonicalPrefix(previous,old))fail("已有 HyperSQL 例程只支持修改主体或 Java 方法绑定，参数和声明属性请通过新建例程维护");if(before.node.key.isEmpty())fail("缺少 SPECIFIC NAME，请重新读取");return "ALTER SPECIFIC ROUTINE "+q(n.schema)+"."+q(before.node.key)+" "+QString::fromUtf8(t.bytes.mid(t.values[h.body].begin));}
    return rewriteStandardRoutine(input,p,n).trimmed();
}
QString standardRoutineCallSql(const ConnectionProfile& p,const SourceDefinition& d){
    QStringList args,declarations,outputs;int index=0;const auto suffix=QUuid::createUuid().toString(QUuid::Id128).left(8);
    for(const auto& arg:d.parameters){const auto split=arg.detail.indexOf(' ');const auto mode=arg.detail.left(split),type=arg.detail.mid(split+1);if(mode=="RETURN")continue;
        if(mode=="OUT" || mode=="INOUT"){
            if(p.driver==K::Derby)fail("Derby 的 OUT / INOUT 参数需要 JDBC CallableStatement 注册，请按参数页使用 JDBC 调用");
            const auto variable="quesail_arg_"+suffix+"_"+QString::number(++index);declarations<<"DECLARE "+variable+" "+type+" DEFAULT NULL;";args<<variable;outputs<<"CALL "+variable+";";
        }else args<<"CAST(NULL AS "+type+")";
    }
    const auto call=qualified(d.node)+"("+args.join(", ")+")";
    if(d.node.kind=="function")return d.creationContext["tableFunction"].toBool()?"SELECT * FROM TABLE("+call+");":"VALUES "+call+";";
    return (declarations.isEmpty()?QString{}:"-- 会话变量仅声明一次；重复调用可从 CALL 开始。\n"+declarations.join('\n')+"\n")+"CALL "+call+";"+(outputs.isEmpty()?QString{}:"\n"+outputs.join('\n'));
}
SourceDesignResult applyStandardRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& requested,const QString& input,bool remove,const Cancellation& c){
    SourceDesignResult out;out.definition=before;std::unique_ptr<Database> db;bool transaction=false,commitAttempted=false,attempted=false,changed=false;
    try{
        const auto sql=standardRoutineChangeSql(p,before,requested,input,remove);db=connectDatabase(p);
        if(p.driver==K::Derby){const auto r=db->transaction(TransactionAction::Begin,c);if(!r.error.isEmpty() || r.cancelled)fail(r.cancelled?QString("操作已停止"):r.error);transaction=true;}
        if(before.exists){const auto fresh=readStandardRoutine(*db,p,before.node,c);if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)fail("例程已被其他会话修改，请重新读取后核对");}
        QSet<QString> previousKeys;
        if(!before.exists && p.driver==K::HsqlDb){auto group=requested;group.key.clear();for(const auto& row:definitions(*db,p,group,c).rows)previousKeys.insert(row[0].toString());}
        QStringList grants;if(p.driver==K::Derby && before.exists && !remove)grants=derbyGrants(*db,before,c);
        attempted=true;if(p.driver==K::Derby && before.exists && !remove)run(*db,standardRoutineDropSql(p,before.node),c);
        run(*db,sql,c);changed=true;for(const auto& grant:grants)run(*db,grant,c);
        if(!remove){auto n=requested;if(p.driver==K::Derby)n.key.clear();else if(!before.exists){n.key.clear();for(const auto& row:definitions(*db,p,n,c).rows)if(!previousKeys.contains(row[0].toString())){if(!n.key.isEmpty())fail("无法唯一确认新建例程");n.key=row[0].toString();}if(n.key.isEmpty())fail("无法确认新建例程的 SPECIFIC NAME");}out.definition=readStandardRoutine(*db,p,n,c);}
        if(transaction){commitAttempted=true;const auto r=db->transaction(TransactionAction::Commit,c);if(!r.error.isEmpty() || r.cancelled)fail(r.cancelled?QString("操作已停止"):r.error);transaction=false;}
        out.applied=true;out.deleted=remove;out.definition.exists=!remove;
    }catch(const std::exception& e){
        out.error=QString::fromUtf8(e.what());out.cancelled=c->load();
        if(transaction && db){try{const auto r=db->transaction(TransactionAction::Rollback,cancellation());out.rolledBack=r.error.isEmpty() && !r.cancelled && !commitAttempted;}catch(const std::exception& recovery){out.warning="回滚未能确认："+QString::fromUtf8(recovery.what());}out.partial=!out.rolledBack;}
        else if(changed){out.applied=true;out.deleted=remove;out.definition.exists=!remove;out.definition.node=requested;out.refreshError=out.error;out.error.clear();out.partial=!remove;}
        else out.partial=attempted && (!db || !db->healthy() || out.cancelled);
    }
    return out;
}
}
