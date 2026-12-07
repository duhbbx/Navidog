#include "quesail/iris_sources.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "intersystems_atelier.hpp"
#include <QRegularExpression>
#include <QJsonArray>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
QString lit(QString s){if(s.contains(QChar(0)))fail("对象标识无效");return "'"+s.replace("'","''")+"'";}
QString q(QString s){if(s.isEmpty() || s.contains(QChar(0)) || s.size()>1024)fail("请选择完整对象名称");return '"'+s.replace("\"","\"\"")+'"';}
QString qualified(const CatalogNode& n){return q(n.schema)+"."+q(n.object);}
QueryResult run(Database& db,const QString& sql,const Cancellation& c,int count=1000) {
    if(c->load())fail("操作已停止");auto r=db.executeDefinition(sql,{count,4*1024*1024,1024*1024},c);
    if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("IRIS 定义或目录超过完整读取上限");return r;
}
QString predicate(const CatalogNode& n) {
    return "ROUTINE_SCHEMA="+lit(n.schema)+" AND ROUTINE_NAME="+lit(n.object)+
        " AND ROUTINE_TYPE="+lit(n.kind.toUpper());
}
int bodyOpen(const QString& source) {
    const auto bytes=source.toUtf8();const auto lexed=sql::lex(bytes.toStdString(),sql::Dialect::SQLite);
    for(const auto& token:lexed.tokens)if(token.kind==sql::TokenKind::Symbol && bytes.mid(token.begin,token.end-token.begin)=="{")
        return QString::fromUtf8(bytes.left(token.begin)).size();
    fail("新建 IRIS 对象请使用 LANGUAGE OBJECTSCRIPT 和 { 方法体 }");
}
IrisSourceRequest request(const SourceDefinition& d,IrisSourceAction action,const QString& body={}) {
    return {action,d.creationContext["className"].toString(),d.creationContext["memberName"].toString(),d.sql,body};
}
QVector<QVariant> irisNativeResult(Database& db,const IrisSourceRequest& request,const Cancellation& c) {
    if(c->load())fail("操作已停止");const auto r=db.irisSource(request,c);
    if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated || r.rows.size()!=1 || r.rows[0].size()!=7)fail("IRIS 源码响应不完整");
    return r.rows[0];
}
QVector<CatalogNode> parameters(Database& db,const CatalogNode& n,const Cancellation& c) {
    const auto r=run(db,"SELECT PARAMETER_NAME,PARAMETER_MODE,IS_RESULT,DATA_TYPE,CHARACTER_MAXIMUM_LENGTH,NUMERIC_PRECISION,NUMERIC_SCALE FROM INFORMATION_SCHEMA.PARAMETERS WHERE SPECIFIC_SCHEMA="+
        lit(n.schema)+" AND SPECIFIC_NAME="+lit(n.object)+" ORDER BY ORDINAL_POSITION",c);
    QVector<CatalogNode> out;
    for(const auto& row:r.rows) {
        auto arg=n;arg.kind="parameter";arg.name=row[0].toString();arg.expandable=false;
        const auto mode=row[2].toString()=="YES"?QString("RETURN"):row[1].toString();auto type=row[3].toString();
        if(type.contains("char",Qt::CaseInsensitive) || type.contains("binary",Qt::CaseInsensitive)) {
            if(row[4].toLongLong()>0 && row[4].toLongLong()<1000000000)type+="("+row[4].toString()+")";
        } else if((type=="decimal" || type=="numeric") && row[5].toInt()>0)type+="("+row[5].toString()+","+row[6].toString()+")";
        arg.detail=mode+" "+type;out<<arg;
    }
    return out;
}
} // namespace
CatalogResult loadIrisSources(Database& db,const ConnectionProfile&,const CatalogNode& folder,const Cancellation& c) {
    CatalogResult out;
    if(isRoutineObject(folder.kind)) {auto n=folder;n.kind="parameters";n.name="参数";n.tableProperties["routineKind"]=folder.kind;out.nodes<<n;return out;}
    if(folder.kind=="parameters"){out.nodes=parameters(db,folder,c);return out;}
    if(folder.kind=="triggers") {
        const auto r=run(db,"SELECT TABLE_SCHEMA,TABLE_NAME,TRIGGER_NAME,ACTION_TIMING,EVENT_MANIPULATION FROM INFORMATION_SCHEMA.TRIGGERS WHERE TABLE_SCHEMA="+
            lit(folder.schema)+(folder.object.isEmpty()?QString{}:" AND TABLE_NAME="+lit(folder.object))+" ORDER BY TABLE_NAME,TRIGGER_NAME",c);
        for(const auto& row:r.rows){auto n=folder;n.kind="trigger";n.schema=row[0].toString();n.key=row[1].toString();n.name=n.object=row[2].toString();n.detail=row[3].toString()+" "+row[4].toString()+" · "+n.key;n.expandable=false;out.nodes<<n;}return out;
    }
    const auto r=run(db,"SELECT ROUTINE_NAME,ROUTINE_TYPE,CLASSNAME,METHOD_OR_QUERY_NAME,DATA_TYPE FROM INFORMATION_SCHEMA.ROUTINES WHERE ROUTINE_SCHEMA="+
        lit(folder.schema)+" ORDER BY ROUTINE_NAME",c,10000);
    for(const auto& row:r.rows) {
        const bool procedure=row[1].toString()=="PROCEDURE";
        if(procedure!=(folder.kind=="procedures"))continue;
        auto n=folder;n.kind=procedure?"procedure":"function";n.name=n.object=row[0].toString();n.key=row[2].toString()+"||"+row[3].toString();
        n.detail=row[2].toString()+"."+row[3].toString();n.expandable=true;
        n.tableProperties["routineKind"]=n.kind;n.tableProperties["className"]=row[2].toString();n.tableProperties["memberName"]=row[3].toString();n.tableProperties["routineIdentityLabel"]=n.detail;out.nodes<<n;
    }
    return out;
}
SourceDefinition readIrisSource(Database& db,const ConnectionProfile& profile,const CatalogNode& n,const Cancellation& c) {
    SourceDefinition d;d.node=n;d.exists=true;QString className,memberName;bool trigger=n.kind=="trigger";
    if(trigger) {
        const auto rows=run(db,"SELECT TABLE_SCHEMA,TABLE_NAME,ACTION_TIMING,EVENT_MANIPULATION,ACTION_ORDER,ACTION_ORIENTATION FROM INFORMATION_SCHEMA.TRIGGERS WHERE TABLE_SCHEMA="+
            lit(n.schema)+" AND TABLE_NAME="+lit(n.key)+" AND TRIGGER_NAME="+lit(n.object),c,2);
        if(rows.rows.size()!=1)fail("触发器不存在或所属表已变化");const auto& row=rows.rows[0];
        const auto table=run(db,"SELECT CLASSNAME FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA="+lit(n.schema)+" AND TABLE_NAME="+lit(n.key),c,2);
        if(table.rows.size()!=1)fail("无法定位触发器所属类");className=table.rows[0][0].toString();
        const auto member=run(db,"SELECT Name FROM %Dictionary.TriggerDefinition WHERE parent="+lit(className)+" AND COALESCE(NULLIF(SqlName,''),Name)="+lit(n.object),c,2);
        if(member.rows.size()!=1)fail("无法定位触发器类成员");memberName=member.rows[0][0].toString();
        d.creationContext={{"table",n.key},{"tableSchema",n.schema},{"timing",row[2].toString()},{"event",row[3].toString()},
            {"order",row[4].toString()},{"orientation",row[5].toString()}};
    } else {
        const auto r=run(db,"SELECT CLASSNAME,METHOD_OR_QUERY_NAME,ROUTINE_TYPE,ROUTINE_BODY FROM INFORMATION_SCHEMA.ROUTINES WHERE "+predicate(n),c,2);
        if(r.rows.size()!=1)fail("例程不存在或身份不唯一");const auto& row=r.rows[0];className=row[0].toString();memberName=row[1].toString();
        if(!n.key.isEmpty() && n.key!=className+"||"+memberName)fail("例程所属类或成员已变化，请刷新目录");
        d.node.key=className+"||"+memberName;d.parameters=parameters(db,n,c);
        if(row[3].toString()=="SQL")d.creationContext["sourceFormat"]="iris-query";
    }
    d.creationContext["className"]=className;d.creationContext["memberName"]=memberName;
    d.node.tableProperties["className"]=className;d.node.tableProperties["memberName"]=memberName;d.node.tableProperties["routineIdentityLabel"]=className+"."+memberName;
    const bool query=d.creationContext["sourceFormat"].toString()=="iris-query";
    if (profile.driver==DatabaseKind::Cache) {
        const auto select=trigger?"SELECT Code,_Language FROM %Dictionary.TriggerDefinition":
            query?"SELECT SqlQuery,'SQL' FROM %Dictionary.QueryDefinition":
                "SELECT Implementation,_Language FROM %Dictionary.MethodDefinition";
        const auto source=db.executeBound(QString(select)+" WHERE parent=? AND Name=?",
            {className,memberName},{2,2*1024*1024,1048576},c);
        if (source.cancelled || c->load()) fail("操作已停止。");
        // Use the owning class version as well as the source when revalidating a drop.
        // Older JDBC drivers can expose a character stream as an identifier.
        const auto version=db.executeBound("SELECT TimeCreated,TimeChanged FROM %Dictionary.ClassDefinition WHERE Name=?",
            {className},{2,65536,8192},c);
        if (version.cancelled || c->load()) fail("操作已停止。");
        if (version.error.isEmpty() && !version.truncated && !version.cellTruncated && version.rows.size()==1 &&
            !version.rows.front().value(1).toString().isEmpty()) {
            d.creationContext["classCreated"]=version.rows.front().value(0).toString();
            d.creationContext["classChanged"]=version.rows.front().value(1).toString();
        }
        d.creationContext["readOnlyDefinition"]=true;
        d.creationContext["readOnlyReason"]="配置连接的 Atelier 源码 API 后，可编辑和编译 Caché 类成员。";
        if (source.error.isEmpty() && !source.truncated && !source.cellTruncated && source.rows.size()==1 &&
            !source.rows.front().value(0).isNull()) {
            d.sql=source.rows.front().value(0).toString();
            d.creationContext["language"]=source.rows.front().value(1).toString();
        }
        if (d.sql.isEmpty()) {
            d.creationContext["readOnlyReason"]="Caché 目录未返回完整成员源码。请检查类字典读取权限及 JDBC 版本。";
        }
        d.creationContext["sourceFormat"]=query?"iris-query":"iris-body";
        if (profile.interSystemsAtelierPort>0 && !d.sql.trimmed().isEmpty()) {
            try {
                cacheAtelierMember(d);
                d.creationContext["readOnlyDefinition"]=false;
                d.creationContext.remove("readOnlyReason");
            } catch (const std::exception& e) {
                d.creationContext["readOnlyReason"]=QString::fromUtf8(e.what());
            }
        }
        return d;
    }
    const auto values=irisNativeResult(db,request(d,query?IrisSourceAction::ReadQuery:trigger?IrisSourceAction::ReadTrigger:IrisSourceAction::ReadMethod),c);
    d.sql=values[0].toString();d.creationContext["language"]=values[1].toString();d.creationContext["readOnlyDefinition"]=values[2].toString()=="1";
    d.creationContext["sourceFormat"]=query?"iris-query":"iris-body";
    QJsonArray args;for(const auto& arg:d.parameters)args.append(QJsonObject{{"name",arg.name},{"type",arg.detail}});d.creationContext["parameterSignature"]=args;return d;
}
QString irisSourceTemplate(const ConnectionProfile&,const CatalogNode& n) {
    if(n.kind=="trigger")return "CREATE TRIGGER "+qualified(n)+" AFTER INSERT ON "+q(n.schema)+"."+q(n.key.isEmpty()?"table_name":n.key)+
        "\nFOR EACH ROW LANGUAGE OBJECTSCRIPT\n{\n    // 在这里编写 {字段名} / {字段名*O} 逻辑\n    QUIT\n}";
    return "CREATE "+n.kind.toUpper()+" "+qualified(n)+"(pvalue INTEGER)"+(n.kind=="function"?"\nRETURNS INTEGER":QString{})+
        "\nLANGUAGE OBJECTSCRIPT\n{\n    "+(n.kind=="function"?"QUIT pvalue":"QUIT")+"\n}";
}
QString irisSourceDropSql(const ConnectionProfile&,const CatalogNode& n) {
    return "DROP "+n.kind.toUpper()+" "+qualified(n)+(n.kind=="trigger"?" FROM "+q(n.schema)+"."+q(n.key):QString{});
}
QString irisSourceCreateSql(const ConnectionProfile&,const CatalogNode& n,const QString& input) {
    if(input.contains(QChar(0)) || input.toUtf8().size()>1048576)fail("IRIS 定义无效或超过 1 MB");
    // The ObjectScript body is opaque to the SQL lexer. Match its outer braces
    // while respecting ObjectScript strings and comments, including nested blocks.
    const auto open=bodyOpen(input);
    const auto prefix=input.left(open).toUtf8();const auto parsed=sql::lex(prefix.toStdString(),sql::Dialect::SQLite);
    if(!parsed.diagnostics.empty())fail("IRIS 对象头部语法无效");QVector<sql::Token> tokens;
    for(const auto& token:parsed.tokens)if(token.kind!=sql::TokenKind::Comment)tokens<<token;
    const auto word=[&](int i){return i<0 || i>=tokens.size()?QString{}:QString::fromUtf8(prefix.mid(tokens[i].begin,tokens[i].end-tokens[i].begin));};
    const auto identifier=[&](int i){auto s=word(i);if(i<0 || i>=tokens.size())fail("对象名称不完整");if(tokens[i].kind==sql::TokenKind::Identifier)return s.mid(1,s.size()-2).replace("\"\"","\"");if(tokens[i].kind!=sql::TokenKind::Word)fail("对象名称无效");return s;};
    int i=1;if(word(0).compare("CREATE",Qt::CaseInsensitive)!=0)fail("新建对象需要完整 CREATE 定义");
    if(word(i).compare("OR",Qt::CaseInsensitive)==0 && word(i+1).compare("REPLACE",Qt::CaseInsensitive)==0)fail("新建对象不能替换已有对象，请先从目录打开");
    if(word(i++).compare(n.kind,Qt::CaseInsensitive)!=0)fail("对象定义类型不匹配");
    QString scope=n.schema,name=identifier(i++);if(word(i)=="."){scope=name;name=identifier(++i);++i;}
    if(scope.compare(n.schema,Qt::CaseInsensitive)!=0 || name.compare(n.object,Qt::CaseInsensitive)!=0)fail("对象定义名称或 Schema 与当前对象不一致");
    if(word(i)==".")fail("对象名称层级过多");
    if(tokens.size()<2 || word(tokens.size()-2).compare("LANGUAGE",Qt::CaseInsensitive)!=0 || word(tokens.size()-1).compare("OBJECTSCRIPT",Qt::CaseInsensitive)!=0)fail("新建模板需要 LANGUAGE OBJECTSCRIPT");
    if(n.kind=="trigger") {
        int on=-1;for(int j=i;j<tokens.size();++j)if(word(j).compare("ON",Qt::CaseInsensitive)==0){on=j;break;}
        if(on<0)fail("触发器需要 ON 表名");
        auto table=identifier(on+1),tableSchema=n.schema;
        if(word(on+2)=="."){tableSchema=table;table=identifier(on+3);}
        if(tableSchema.compare(n.schema,Qt::CaseInsensitive)!=0 || (!n.key.isEmpty() && table.compare(n.key,Qt::CaseInsensitive)!=0))fail("触发器所属表与当前对象不一致");
    }
    if(isRoutineObject(n.kind))for(int j=i;j<tokens.size();++j)if(word(j).compare("FOR",Qt::CaseInsensitive)==0)fail("新建例程使用独立生成类；已有类成员请在原项目中新增");
    int depth=0,end=-1;bool string=false,line=false,block=false;
    for(int j=open;j<input.size();++j) {
        const auto ch=input[j];const auto next=j+1<input.size()?input[j+1]:QChar{};
        if(line){if(ch=='\n')line=false;continue;}
        if(block){if(ch=='*' && next=='/'){block=false;++j;}continue;}
        if(string){if(ch=='"'){if(next=='"')++j;else string=false;}continue;}
        if(ch=='"'){string=true;continue;}if(ch==';' || (ch=='/' && next=='/')){line=true;continue;}
        if(ch=='/' && next=='*'){block=true;++j;continue;}
        if(ch=='&' && input.mid(j,4).compare("&sql",Qt::CaseInsensitive)==0) {
            int start=j+4;while(start<input.size() && input[start].isSpace())++start;
            if(start<input.size() && input[start]=='(') {
                int sqlDepth=1,k=start+1;QChar quote;bool comment=false,sqlBlock=false;
                for(;k<input.size();++k) {
                    const auto value=input[k],after=k+1<input.size()?input[k+1]:QChar{};
                    if(comment){if(value=='\n')comment=false;continue;}
                    if(sqlBlock){if(value=='*' && after=='/'){sqlBlock=false;++k;}continue;}
                    if(!quote.isNull()){if(value==quote){if(after==quote)++k;else quote={};}continue;}
                    if(value=='\'' || value=='"'){quote=value;continue;}
                    if(value=='-' && after=='-'){comment=true;++k;continue;}
                    if(value=='/' && after=='*'){sqlBlock=true;++k;continue;}
                    if(value=='(')++sqlDepth;else if(value==')' && --sqlDepth==0)break;
                }
                if(sqlDepth)fail("IRIS 嵌入 SQL 的括号尚未闭合");j=k;continue;
            }
        }
        if(ch=='{')++depth;else if(ch=='}' && --depth==0){end=j;break;}
    }
    if(end<0 || string || block)fail("IRIS 方法体的括号、字符串或注释尚未闭合");
    const auto suffix=input.mid(end+1).trimmed();if(!suffix.isEmpty() && suffix!=";")fail("对象编辑器一次只保存一个定义，请移除后续 SQL");
    return input.left(end+1);
}
SourceDesignResult applyIrisSource(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& n,const QString& input,bool remove,const Cancellation& c) {
    SourceDesignResult out;out.definition=before;bool attempted=false,atelierWrite=false;std::unique_ptr<Database> db;
    try {
        if(p.readOnly || p.http.enabled)fail("IRIS 修改需要可写的直连或 SSH 连接");
        if(n.schema.isEmpty() || isSystemCatalogNode(p.driver,n))fail("请选择用户 Schema 中的对象");
        if(remove && !before.exists)fail("对象尚未创建");
        if (before.exists && !remove && p.driver==DatabaseKind::Cache && p.interSystemsAtelierPort==0)
            fail("请在连接的高级设置中填写 Atelier 源码 API 端口。");
        if (before.exists && (before.node.kind!=n.kind || before.node.database!=n.database ||
            before.node.schema!=n.schema || before.node.object!=n.object ||
            (!n.key.isEmpty() && before.node.key!=n.key)))
            fail("对象与原定义不一致，请重新选择。");
        const auto create=!before.exists && !remove?irisSourceCreateSql(p,n,input):QString{};
        auto actual=n;
        if(!before.exists && n.kind=="trigger") {
            const auto bytes=create.left(bodyOpen(create)).toUtf8();const auto parsed=sql::lex(bytes.toStdString(),sql::Dialect::SQLite);
            QVector<sql::Token> tokens;for(const auto& token:parsed.tokens)if(token.kind!=sql::TokenKind::Comment)tokens<<token;
            const auto text=[&](int i){auto s=QString::fromUtf8(bytes.mid(tokens[i].begin,tokens[i].end-tokens[i].begin));return tokens[i].kind==sql::TokenKind::Identifier?s.mid(1,s.size()-2).replace("\"\"","\""):s;};
            for(int i=0;i+1<tokens.size();++i)if(tokens[i].kind==sql::TokenKind::Word && text(i).compare("ON",Qt::CaseInsensitive)==0) {
                actual.key=text(i+1);if(i+3<tokens.size() && text(i+2)==".")actual.key=text(i+3);break;
            }
        }
        auto scoped=scopeDatabase(p,n);
        scoped.advanced.initialSql.clear();
        db=connectDatabase(scoped);
        if(before.exists) {
            if (p.driver==DatabaseKind::Cache && before.creationContext.value("classChanged").toString().isEmpty())
                fail("缺少 Caché 所属类版本，无法核对操作目标。");
            const auto fresh=readIrisSource(*db,scoped,before.node,c);
            if(fresh.node.key!=before.node.key || fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)
                fail("例程或触发器已被其他会话修改，请重新读取后核对。");
            if (!remove && p.driver==DatabaseKind::Cache) {
                const auto member=cacheAtelierMember(fresh);
                const auto atelier=connectAtelier(scoped);
                const auto original=readAtelierClass(atelier.request,scoped.database,member,c);
                const auto updated=atelierClassMemberXml(original.xml,member,input);
                if (c->load()) fail("操作已停止。");
                atelierWrite=true;
                writeAtelierClass(atelier.request,scoped.database,member,original,updated,c);
                out.applied=true;
                out.definition.sql=input;
                try {
                    const auto saved=readIrisSource(*db,scoped,before.node,c);
                    const auto savedMember=cacheAtelierMember(saved);
                    if (savedMember.owner!=member.owner || savedMember.name!=member.name ||
                        savedMember.created!=member.created ||
                        savedMember.body.trimmed()!=input.trimmed())
                        fail("服务器上的成员源码已变化，请重新读取后编译。");
                    readAtelierClass(atelier.request,scoped.database,savedMember,c);
                    compileAtelierClass(atelier.request,scoped.database,savedMember,c);
                } catch (const std::exception& e) {
                    out.warning="源码已提交，未能确认所属类已编译。"+QString::fromUtf8(e.what());
                }
                try { out.definition=readIrisSource(*db,scoped,before.node,cancellation()); }
                catch (const std::exception& e) { out.refreshError=QString::fromUtf8(e.what()); }
                return out;
            }
            if(!remove) {
                if(before.creationContext["readOnlyDefinition"].toBool())fail("此定义只读，请在所属类中维护");
                const bool query=before.creationContext["sourceFormat"].toString()=="iris-query";
                attempted=true;const auto values=irisNativeResult(*db,request(before,query?IrisSourceAction::SaveQuery:n.kind=="trigger"?IrisSourceAction::SaveTrigger:IrisSourceAction::SaveMethod,input),c);
                if(values[3].toString()!="1") {out.error=values[5].toString();out.warning=values[6].toString();out.restored=values[4].toString()=="1";out.partial=!out.warning.isEmpty();return out;}
            }
        }
        if (remove || !before.exists) {
            auto ddl=remove?irisSourceDropSql(p,before.node):create;
            if (remove && isRoutineObject(n.kind)) {
                const auto className=before.creationContext.value("className").toString();
                const auto parts=className.split('.');
                if (parts.isEmpty() || std::any_of(parts.cbegin(),parts.cend(),[](const QString& part) {
                    return !QRegularExpression(R"(\A[%_\p{L}][\p{L}\p{N}_]*\z)").match(part).hasMatch();
                })) fail("未能确认有效的例程投影类。");
                ddl+=" FROM "+className;
            }
            attempted=true;
            run(*db,ddl,c);
        }
        out.applied=true;out.deleted=remove;out.definition.node=actual;out.definition.exists=!remove;
        if(!remove)try{out.definition=readIrisSource(*db,p,actual,c);}catch(const std::exception& e){out.refreshError=QString::fromUtf8(e.what());out.definition.sql=before.exists?input:create;}
    } catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=c->load();out.partial=atelierWrite || (attempted && (out.cancelled || (db && !db->healthy())));}
    return out;
}
QueryResult compileIrisSource(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c) {
    if(n.schema.isEmpty() || isSystemCatalogNode(p.driver,n))fail("请选择用户 Schema 中的对象");
    const auto d=readIrisSource(db,p,n,c);
    if (p.driver==DatabaseKind::Cache) {
        const auto member=cacheAtelierMember(d);
        const auto atelier=connectAtelier(p);
        readAtelierClass(atelier.request,p.database,member,c);
        compileAtelierClass(atelier.request,p.database,member,c);
        return {};
    }
    if(d.creationContext["readOnlyDefinition"].toBool())fail("此源码只读，请在所属类中编译");
    const auto values=irisNativeResult(db,request(d,d.creationContext["sourceFormat"].toString()=="iris-query"?IrisSourceAction::CompileQuery:n.kind=="trigger"?IrisSourceAction::CompileTrigger:IrisSourceAction::CompileMethod),c);
    QueryResult r;if(values[3].toString()!="1")r.error=values[5].toString();return r;
}
} // namespace quesail
