#include "navidog/package_members.hpp"
#include <QCryptographicHash>
#include <QMap>
#include <stdexcept>
namespace navidog {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
QString lit(QString s){return "'"+s.replace("'","''")+"'";}
QString packageName(const CatalogNode& n){return n.tableProperties.value("packageName",n.object).toString();}
QueryResult run(Database& db,const QString& s,const Cancellation& c,int limit=1000){
    if(c->load())fail("操作已停止");auto r=db.executeDefinition(s,{limit,4*1024*1024,1024*1024},c);
    if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("包成员或参数超过完整读取上限");return r;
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
}
bool supportsPackageMembers(K k){return usesOracleSql(k) || k==K::Firebird;}
CatalogNode packageMemberBody(const CatalogNode& n){auto body=n;body.kind="packageBody";body.object=body.name=packageName(n);body.key.clear();body.tableProperties.remove("packageName");body.tableProperties.remove("routineKind");return body;}
CatalogResult loadPackageMembers(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    CatalogResult out;try{
        if(!supportsPackageMembers(p.driver))return out;
        if(n.kind=="parameters"){auto member=n;member.kind=n.tableProperties.value("routineKind").toString();out.nodes=readPackageMember(db,p,member,c).parameters;return out;}
        if(isPackageMember(n)){auto folder=n;folder.kind="parameters";folder.name="参数";folder.tableProperties["routineKind"]=n.kind;out.nodes<<folder;return out;}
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
        if(remove || !before.exists)fail("包成员的增删请通过完整包规范和包体完成");
        if(!supportsPackageMembers(p.driver) || !isPackageMember(n) || n.kind!=before.node.kind || n.object!=before.node.object || n.schema!=before.node.schema || n.database!=before.node.database || n.key!=before.node.key || packageName(n)!=packageName(before.node))fail("不能改变包成员身份，请重新读取");
        if(p.readOnly || p.http.enabled)fail("保存包成员需要可写直连或 SSH 会话");
        auto db=connectDatabase(p);const auto fresh=readPackageMember(*db,p,n,c);
        if(fresh.creationContext["memberSpecHash"]!=before.creationContext["memberSpecHash"])fail("包规范已变化，请重新读取后保存包体");
        auto baseline=before;baseline.node=packageMemberBody(n);baseline.creationContext.remove("memberSpecHash");baseline.creationContext.remove("selectable");
        out=applyPackageChanges(*db,p,baseline,baseline.node,text,false,c);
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
