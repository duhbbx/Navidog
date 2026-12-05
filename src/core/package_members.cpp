#include "navidog/package_members.hpp"
#include <QCryptographicHash>
#include <QMap>
#include <QSet>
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
}
bool supportsPackageMembers(K k){return usesOracleSql(k) || k==K::Firebird || k==K::Dameng;}
CatalogNode packageMemberBody(const CatalogNode& n){auto body=n;body.kind="packageBody";body.object=body.name=packageName(n);body.key.clear();body.tableProperties.remove("packageName");body.tableProperties.remove("routineKind");return body;}
CatalogResult loadPackageMembers(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    CatalogResult out;try{
        if(!supportsPackageMembers(p.driver))return out;
        if(n.kind=="parameters"){auto member=n;member.kind=n.tableProperties.value("routineKind").toString();out.nodes=readPackageMember(db,p,member,c).parameters;return out;}
        if(isPackageMember(n)){auto folder=n;folder.kind="parameters";folder.name="参数";folder.tableProperties["routineKind"]=n.kind;out.nodes<<folder;return out;}
        if (p.driver == K::Dameng) return damengMembers(db, n, c);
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
