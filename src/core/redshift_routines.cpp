#include "navidog/redshift_routines.hpp"
#include "navidog/redshift_catalog.hpp"
#include "navidog/query_context.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/sql.hpp"
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>
namespace navidog {
namespace {
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
QString lit(QString s){if(s.contains(QChar(0)))fail("标识符无效");return "'"+s.replace("'","''")+"'";}
QString q(const QString& s){if(s.isEmpty() || s.contains(QChar(0)) || s.size()>1024)fail("请选择完整的例程身份");return quoteIdentifier(s,DatabaseKind::Redshift);}
QString qualified(const CatalogNode& n){return q(n.schema)+"."+q(n.object);}
QString oid(const CatalogNode& n){if(!QRegularExpression("^[1-9][0-9]{0,9}$").match(n.key).hasMatch())fail("请刷新目录并选择带精确 OID 的例程");return n.key;}
QString predicate(const CatalogNode& n){return "n.nspname="+lit(n.schema)+" AND p.proname="+lit(n.object)+" AND p.prokind="+lit(n.kind=="procedure"?"p":"f");}
QueryResult run(Database& db,const QString& s,const Cancellation& c,int count=1000){
    if(c->load())fail("操作已停止");auto r=db.executeDefinition(s,{count,4*1024*1024,1024*1024},c);
    if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("例程元数据超过完整读取上限");return r;
}
void tx(Database& db,TransactionAction a,const Cancellation& c){auto r=db.transaction(a,c);if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);}
QSet<QString> identities(Database& db,const CatalogNode& n,const Cancellation& c){
    const auto r=run(db,"SELECT p.prooid::varchar FROM pg_proc_info p JOIN pg_namespace n ON n.oid=p.pronamespace WHERE "+predicate(n),c);
    QSet<QString> ids;for(const auto& row:r.rows)ids.insert(row[0].toString());return ids;
}
struct Tokens {
    QByteArray bytes;QVector<sql::Token> values;
    explicit Tokens(const QString& s):bytes(s.toUtf8()) {auto r=sql::lex(bytes.toStdString(),sql::Dialect::PostgreSQL);if(!r.diagnostics.empty())fail(QString::fromStdString(r.diagnostics.front().message));for(auto t:r.tokens)if(t.kind!=sql::TokenKind::Comment)values<<t;}
    QString text(int i)const{return i<0 || i>=values.size()?QString{}:QString::fromUtf8(bytes.mid(values[i].begin,values[i].end-values[i].begin));}
    bool word(int i,const char* s)const{return i>=0 && i<values.size() && values[i].kind==sql::TokenKind::Word && text(i).compare(QLatin1String(s),Qt::CaseInsensitive)==0;}
    QString name(int i)const {auto s=text(i);if(i<0 || i>=values.size())fail("例程名称不完整");if(values[i].kind==sql::TokenKind::Identifier)return s.mid(1,s.size()-2).replace("\"\"","\"");if(values[i].kind!=sql::TokenKind::Word)fail("例程名称无效");return s.toLower();}
};
struct Header {QString name,schema,kind;int begin=0,end=0,operationEnd=0;};
Header header(const Tokens& t){
    if(!t.word(0,"CREATE"))fail("例程编辑器需要完整 CREATE 定义");int i=1;if(t.word(i,"OR") && t.word(i+1,"REPLACE"))i+=2;
    Header h;h.operationEnd=t.values.value(i-1).end;
    if(!t.word(i,"FUNCTION") && !t.word(i,"PROCEDURE"))fail("此编辑器保存 SQL 函数和 PL/pgSQL 存储过程");h.kind=t.text(i++).toLower();h.begin=t.values.value(i).begin;h.name=t.name(i);h.end=t.values[i].end;
    if(t.text(i+1)=="."){h.schema=h.name;h.name=t.name(i+2);h.end=t.values[i+2].end;if(t.text(i+3)==".")fail("请在当前数据库内编辑例程");}
    return h;
}
QString checkedTypes(const QString& signature){
    const Tokens t("("+signature+")");int depth=0;
    for(int i=0;i<t.values.size();++i){const auto s=t.text(i);if(t.values[i].kind==sql::TokenKind::String || s==";")fail("例程参数签名无效");if(s=="(")++depth;if(s==")" && (--depth<0 || (depth==0 && i+1<t.values.size())))fail("例程参数签名无效");}
    if(depth)fail("例程参数签名无效");return signature;
}
QString argumentPositions() {
    // Redshift documents generate_series as unsupported. Constants keep
    // catalog argument indexing on ordinary SQL expressions.
    return "WITH d(n) AS (SELECT 0 UNION ALL SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT 3 "
           "UNION ALL SELECT 4 UNION ALL SELECT 5 UNION ALL SELECT 6 UNION ALL SELECT 7 "
           "UNION ALL SELECT 8 UNION ALL SELECT 9), positions(i) AS "
           "(SELECT a.n+10*b.n+1 FROM d a CROSS JOIN d b) ";
}
QString dollarBody(const QString& body){QString tag="$navidog$";for(int i=0;body.contains(tag);++i)tag="$navidog_"+QString::number(i)+"$";return tag+"\n"+body+"\n"+tag;}
void addArg(SourceDefinition& d,QString name,QString mode,QString type){auto n=d.node;n.kind="parameter";n.name=name;n.detail=mode+" "+type;n.expandable=false;d.parameters<<n;}
}
QString redshiftRoutineTemplate(const ConnectionProfile&,const CatalogNode& n){
    return n.kind=="function"?"CREATE FUNCTION "+qualified(n)+"(INTEGER)\nRETURNS INTEGER\nIMMUTABLE\nAS $$ SELECT $1 $$ LANGUAGE sql;":
        "CREATE PROCEDURE "+qualified(n)+"(IN p_value INTEGER)\nAS $$\nBEGIN\n    RAISE INFO 'value: %', p_value;\nEND;\n$$ LANGUAGE plpgsql;";
}
QString redshiftRoutineDropSql(const ConnectionProfile&,const CatalogNode& n){oid(n);if(!n.tableProperties.value("routineSignatureComplete").toBool())fail("请重新读取完整例程参数签名");return "DROP "+n.kind.toUpper()+" "+qualified(n)+"("+checkedTypes(n.detail)+")";}
QString rewriteRedshiftRoutine(const QString& text,const ConnectionProfile&,const CatalogNode& n){const Tokens t(text);const auto h=header(t);auto bytes=t.bytes;bytes.replace(h.begin,h.end-h.begin,qualified(n).toUtf8());return QString::fromUtf8(bytes);}
QString redshiftRoutineChangeSql(const QString& text,const ConnectionProfile& p,const CatalogNode& n,bool existing){
    if(p.readOnly || p.http.enabled)fail("例程修改需要可写的直连或 SSH 连接");if(text.contains(QChar(0)) || text.toUtf8().size()>4*1024*1024)fail("例程定义无效或超过 4 MB");
    const Tokens t(text);const auto h=header(t);if(h.kind!=n.kind || h.name!=n.object || (!h.schema.isEmpty() && h.schema!=n.schema))fail("定义中的名称、类型或 Schema 与当前例程不一致");
    if(sql::splitStatements(t.bytes.toStdString(),sql::Dialect::PostgreSQL).size()!=1)fail("一次只保存一个完整例程定义");
    if(n.kind=="function") {bool sqlLanguage=false;for(int i=0;i<t.values.size()-1;++i)if(t.word(i,"LANGUAGE") && t.word(i+1,"SQL"))sqlLanguage=true;if(!sqlLanguage)fail("此编辑器仅重建 SQL UDF；Python 或 Lambda UDF 使用对应的发布流程");}
    auto bytes=t.bytes;bytes.replace(h.begin,h.end-h.begin,qualified(n).toUtf8());bytes.replace(t.values[0].begin,h.operationEnd-t.values[0].begin,existing?"CREATE OR REPLACE":"CREATE");return QString::fromUtf8(bytes).trimmed();
}
CatalogResult loadRedshiftRoutines(Database& db,const ConnectionProfile& p,const CatalogNode& folder,const Cancellation& c){
    if (!folder.database.isEmpty()) redshiftCurrentDatabase(db,folder.database,c);
    CatalogResult out;if(isRoutineObject(folder.kind)){auto n=folder;n.kind="parameters";n.name="参数";n.tableProperties["routineKind"]=folder.kind;out.nodes<<n;return out;}
    if(folder.kind=="parameters"){auto n=folder;n.kind=n.tableProperties.value("routineKind",QString("function")).toString();out.nodes=readRedshiftRoutine(db,p,n,c).parameters;return out;}
    const auto kind=folder.kind=="procedures"?QString("procedure"):QString("function");
    const auto r=run(db,"SELECT p.proname,p.prooid::varchar,p.pronargs,l.lanname FROM pg_proc_info p JOIN pg_namespace n ON n.oid=p.pronamespace JOIN pg_language l ON l.oid=p.prolang WHERE n.nspname="+lit(folder.schema)+" AND p.prokind="+lit(kind=="procedure"?"p":"f")+" AND p.proowner<>1 ORDER BY p.proname,p.prooid",c);
    if(r.rows.isEmpty())return out;QStringList ids;for(const auto& row:r.rows){auto n=folder;n.key=row[1].toString();ids<<oid(n);}
    const auto args=run(db,argumentPositions()+
        "SELECT p.prooid::varchar,a.i,format_type(p.proargtypes[a.i-1],NULL) "
        "FROM pg_proc_info p CROSS JOIN positions a WHERE p.prooid IN ("+ids.join(',')+
        ") AND a.i<=p.pronargs ORDER BY p.prooid,a.i",c,32768);
    QMap<QString,QStringList> types;for(const auto& row:args.rows)types[row[0].toString()]<<row[2].toString();
    for(const auto& row:r.rows){auto n=folder;n.kind=kind;n.name=n.object=row[0].toString();n.key=row[1].toString();n.detail=types[n.key].join(", ");n.tableProperties["routineKind"]=kind;n.tableProperties["routineSignatureComplete"]=types[n.key].size()==row[2].toInt();n.tableProperties["language"]=row[3].toString();n.expandable=true;out.nodes<<n;}
    return out;
}
SourceDefinition readRedshiftRoutine(Database& db,const ConnectionProfile&,const CatalogNode& n,const Cancellation& c){
    if (!n.database.isEmpty()) redshiftCurrentDatabase(db,n.database,c);
    SourceDefinition d;d.node=n;d.exists=true;
    const auto r=run(db,"SELECT p.prosrc,l.lanname,format_type(p.prorettype,NULL),p.provolatile,pg_get_userbyid(p.proowner) FROM pg_proc_info p JOIN pg_namespace n ON n.oid=p.pronamespace JOIN pg_language l ON l.oid=p.prolang WHERE p.prooid="+oid(n)+" AND "+predicate(n),c,2);
    if(r.rows.size()!=1)fail("例程不存在或身份已变化");const auto& row=r.rows[0];const auto language=row[1].toString();
    const auto args=run(db,argumentPositions()+
        "SELECT p.proargnames[a.i],COALESCE(p.proargmodes[a.i],'i'),"
        "format_type(CASE WHEN p.proallargtypes IS NULL THEN p.proargtypes[a.i-1] "
        "ELSE p.proallargtypes[a.i] END,NULL) FROM pg_proc_info p CROSS JOIN positions a WHERE p.prooid="+oid(n)+
        " AND a.i<=CASE WHEN p.proallargtypes IS NULL THEN p.pronargs ELSE "
        "1+LENGTH(p.proallargtypes::varchar)-LENGTH(REPLACE(p.proallargtypes::varchar,',','')) END ORDER BY a.i",c);
    if (args.rows.size()>=100) fail("Redshift 例程参数超过完整读取上限。");
    QStringList signature;
    for(int i=0;i<args.rows.size();++i){const auto& a=args.rows[i];const auto mode=a[1].toString()=="o"?QString("OUT"):a[1].toString()=="b"?QString("INOUT"):QString("IN");auto name=a[0].toString();if(name.isEmpty())name="$"+QString::number(i+1);const auto type=a[2].toString();addArg(d,name,mode,type);if(mode!="OUT")signature<<type;}
    d.node.detail=signature.join(", ");d.node.tableProperties["routineSignatureComplete"]=true;
    d.creationContext={{"language",language},{"owner",row[4].toString()},{"signature",d.node.detail}};
    if(n.kind=="procedure") {
        const auto ddl=run(db,"SHOW PROCEDURE "+qualified(n)+"("+checkedTypes(d.node.detail)+")",c,2);if(ddl.rows.size()!=1)fail("无法唯一读取存储过程完整定义");d.sql=ddl.rows[0][0].toString();
    }else {
        if(language!="sql" && language!="plpythonu")fail("Lambda 或外部 UDF 的完整部署定义不在此目录中，请使用其发布流程");
        if(row[0].toString().trimmed().isEmpty())fail("无权读取完整例程源码");
        const auto volatility=row[3].toString()=="i"?QString("IMMUTABLE"):row[3].toString()=="s"?QString("STABLE"):QString("VOLATILE");
        QStringList declarations;for(int i=0;i<args.rows.size();++i){const auto& a=args.rows[i];declarations<<(language=="plpythonu" && !a[0].toString().isEmpty()?q(a[0].toString())+" ":QString{})+a[2].toString();}
        d.sql="CREATE OR REPLACE FUNCTION "+qualified(n)+"("+declarations.join(", ")+")\nRETURNS "+row[2].toString()+"\n"+volatility+"\nAS "+dollarBody(row[0].toString())+" LANGUAGE "+language+";";addArg(d,"RETURN","RETURN",row[2].toString());
        if(language!="sql")d.creationContext["readOnlyDefinition"]=true;
    }
    if(d.sql.trimmed().isEmpty())fail("未返回完整定义");return d;
}
void validateRedshiftRoutine(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                             const Cancellation& cancel) {
    if (profile.readOnly || profile.http.enabled || isSystemCatalogNode(profile.driver,node))
        fail("请选择可写 Redshift 用户例程。");
    const auto definition=readRedshiftRoutine(db,profile,node,cancel);
    if (definition.creationContext.value("readOnlyDefinition").toBool())
        fail("此 Redshift 例程使用只读发布类型。");
    applyQuerySchema(db,profile,node.schema,cancel);
    tx(db,TransactionAction::Begin,cancel);
    try {
        const auto before=identities(db,node,cancel);
        run(db,redshiftRoutineChangeSql(definition.sql,profile,node,true),cancel);
        if (identities(db,node,cancel)!=before) fail("例程签名在验证期间变化。");
        tx(db,TransactionAction::Rollback,cancel);
    } catch (...) {
        try { tx(db,TransactionAction::Rollback,cancellation()); } catch (...) {}
        throw;
    }
}

SourceDesignResult applyRedshiftRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& n,const QString& input,bool remove,const Cancellation& c){
    SourceDesignResult out;out.definition=before;std::unique_ptr<Database> db;bool transaction=false,committing=false;
    try {
        if(p.readOnly || p.http.enabled)fail("例程修改需要可写的直连或 SSH 连接");if(remove && !before.exists)fail("例程尚未创建");
        const auto statement=remove?QString{}:redshiftRoutineChangeSql(input,p,n,before.exists);
        if (isSystemCatalogNode(p.driver,n)) fail("Redshift 系统例程仅供查看。");
        auto connection=p;
        connection.advanced.initialSql.clear();
        db=connectDatabase(connection);
        redshiftCurrentDatabase(*db,n.database,c);
        applyQuerySchema(*db,p,n.schema,c);
        db->setAutoCommit(false);tx(*db,TransactionAction::Begin,c);transaction=true;
        if(before.exists){const auto fresh=readRedshiftRoutine(*db,p,before.node,c);if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)fail("例程已被其他会话修改，请重新读取后核对");}
        const auto prior=identities(*db,n,c);run(*db,remove?redshiftRoutineDropSql(p,before.node):statement,c);
        auto actual=n;
        if(!remove){const auto now=identities(*db,n,c);if(before.exists && now!=prior)fail("已有例程参数签名发生变化，请新建重载；本次修改已回滚");if(before.exists)actual=before.node;else{const auto created=now-prior;if(created.size()!=1)fail("无法唯一确认新建例程");actual.key=*created.cbegin();}out.definition=readRedshiftRoutine(*db,p,actual,c);}
        committing=true;tx(*db,TransactionAction::Commit,c);transaction=false;out.applied=true;out.deleted=remove;out.definition.exists=!remove;
    }catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=c->load();if(transaction && db)try{tx(*db,TransactionAction::Rollback,cancellation());out.rolledBack=!committing;out.partial=committing;}catch(...){out.partial=true;}}
    return out;
}
}
