#include "navidog/informix.hpp"
#include "navidog/bigquery.hpp"
#include "navidog/vendor_routines.hpp"
#include "navidog/query_context.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/package_members.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/snowflake_catalog.hpp"
#include "navidog/spanner.hpp"
#include <QJsonArray>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QRegularExpression>
#include <stdexcept>

namespace navidog {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}
bool domestic(K k){return k==K::XuguDb || k==K::Informix || k==K::GBase8s || k==K::SunDb || k==K::Oscar || usesTranswarpWarehouse(k);}
bool transwarp(K k){return usesTranswarpWarehouse(k);}
bool googleSql(K k){return k==K::BigQuery || k==K::Spanner;}
sql::Dialect dialect(K k){return k==K::Trino?sql::Dialect::Trino:googleSql(k)?sql::Dialect::MySQL:(k==K::SapHana || domestic(k))?sql::Dialect::Oracle:sql::Dialect::PostgreSQL;}
QString lit(QString s){if(s.contains(QChar(0)))fail("标识符包含空字符");return "'"+s.replace("'","''")+"'";}
QString q(const QString& s,K k){if(s.isEmpty() || s.contains(QChar(0)) || s.size()>1024)fail("对象标识符无效");return quoteIdentifier(s,usesTranswarpWarehouse(k) ? K::Oracle : k);}
QString database(const ConnectionProfile& p,const CatalogNode& n){return n.database.isEmpty()?p.database:n.database;}
QString qualified(const ConnectionProfile& p,const CatalogNode& n) {
    if (usesTranswarpWarehouse(p.driver) && isPackageMember(n))
        return q(packageMemberBody(n).object,p.driver)+'.'+q(n.object,p.driver);
    if (p.driver==K::GBase8s && isPackageMember(n)) {
        const auto bare=n.tableProperties.value("gbase8sBareMember").toString();
        static const QRegularExpression identifier(R"(\A[\p{L}_][\p{L}\p{N}_$]*\z)");
        const auto member=identifier.match(bare).hasMatch() && bare.compare(n.object,Qt::CaseInsensitive)==0 ?
            bare : q(n.object,p.driver);
        return q(packageMemberBody(n).object,p.driver)+"."+member;
    }
    if(p.driver==K::GBase8s || p.driver==K::Informix)return q(n.object,p.driver);
    const auto scope=transwarp(p.driver) && n.schema.isEmpty()?database(p,n):n.schema;
    if(scope.isEmpty())fail("请选择带有 Schema 或数据集的例程");
    if(p.driver==K::BigQuery) return bigQueryRelationName(p,n);
    if(p.driver==K::Spanner)return spannerObjectName(p,n);
    return ((p.driver==K::Snowflake || p.driver==K::Trino)?q(database(p,n),p.driver)+".":QString{})+
        q(scope,p.driver)+"."+q(n.object,p.driver);
}
QByteArray bigQueryLexicalSource(QByteArray bytes) {
    // Keep byte offsets while treating GoogleSQL triple-quoted bodies as one string.
    for(int i=0;i<bytes.size();++i) {
        if((bytes[i]=='-' && i+1<bytes.size() && bytes[i+1]=='-') || bytes[i]=='#') {
            while(i<bytes.size() && bytes[i]!='\n')++i;continue;
        }
        if(bytes[i]=='/' && i+1<bytes.size() && bytes[i+1]=='*') {
            i+=2;while(i+1<bytes.size() && !(bytes[i]=='*' && bytes[i+1]=='/'))++i;++i;continue;
        }
        const auto quote=bytes[i];
        if(quote!='\'' && quote!='"' && quote!='`')continue;
        const bool triple=quote!='`' && i+2<bytes.size() && bytes[i+1]==quote && bytes[i+2]==quote;
        if(!triple) {
            for(++i;i<bytes.size();++i) {
                if(bytes[i]=='\\'){++i;continue;}
                if(bytes[i]!=quote)continue;
                if(i+1<bytes.size() && bytes[i+1]==quote){++i;continue;}
                break;
            }
            continue;
        }
        int end=i+3;
        for(;end+2<bytes.size();++end) {
            if(bytes[end]!=quote || bytes[end+1]!=quote || bytes[end+2]!=quote)continue;
            int escapes=0;for(int j=end-1;j>=i && bytes[j]=='\\';--j)++escapes;
            if(escapes%2==0)break;
        }
        if(end+2>=bytes.size())fail("GoogleSQL 多行字符串尚未闭合");
        for(int j=i;j<end+3;++j)if(bytes[j]!='\n' && bytes[j]!='\r')bytes[j]=' ';
        bytes[i]='\'';bytes[end+2]='\'';i=end+2;
    }
    return bytes;
}
QueryResult run(Database& db,const QString& sql,const Cancellation& c,int rows=1000) {
    if(c->load())fail("操作已停止");
    auto r=db.executeDefinition(sql,{rows,4*1024*1024,1024*1024},c);
    if(r.cancelled)fail("操作已停止");
    if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("例程定义或目录超过完整读取上限");
    return r;
}
bool spannerFunctionDdl(const QString& text) {
    return QRegularExpression("^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?FUNCTION\\b",QRegularExpression::CaseInsensitiveOption).match(text).hasMatch();
}
struct Tokens {
    QByteArray bytes,lexical;QVector<sql::Token> values;
    Tokens(const QString& s,K k):bytes(s.toUtf8()) {
        lexical=googleSql(k)?bigQueryLexicalSource(bytes):bytes;
        const auto parsed=sql::lex(lexical.toStdString(),dialect(k));
        if(!parsed.diagnostics.empty())fail(QString::fromStdString(parsed.diagnostics.front().message));
        for(auto t:parsed.tokens)if(t.kind!=sql::TokenKind::Comment)values<<t;
    }
    QString text(int i)const{return i<0 || i>=values.size()?QString{}:QString::fromUtf8(bytes.mid(values[i].begin,values[i].end-values[i].begin));}
    bool word(int i,const char* s)const{return i>=0 && i<values.size() && values[i].kind==sql::TokenKind::Word && text(i).compare(QLatin1String(s),Qt::CaseInsensitive)==0;}
    QString name(int i,K k)const {
        auto s=text(i);
        if(i<0 || i>=values.size())fail("例程名称不完整");
        if(values[i].kind==sql::TokenKind::Identifier){const auto ch=s.left(1);return s.mid(1,s.size()-2).replace(ch+ch,ch);}
        if(values[i].kind!=sql::TokenKind::Word)fail("例程名称无效");
        if(k==K::Informix || k==K::GBase8s)return s.toLower();
        return k==K::Snowflake || k==K::SapHana || k==K::SunDb || k==K::Oscar || k==K::XuguDb?s.toUpper():s;
    }
};
struct Header {
    QString kind;QStringList parts;QStringList types,names,modes;
    int begin=0,end=0,operationBegin=0,operationEnd=0,body=-1;
    bool table=false;
};
QStringList parameterTypes(const QString& signature,K k,QStringList* names=nullptr,QStringList* modes=nullptr) {
    const Tokens t(signature,k);QStringList types;
    int begin=t.text(0)=="("?1:0,depth=0;
    const auto append=[&](int end) {
        if(end<=begin)return;
        int first=begin;QString mode="IN",name;
        if(t.word(first,"IN") || t.word(first,"OUT") || t.word(first,"INOUT"))mode=t.text(first++).toUpper();
        // These vendors require argument names; the stored signature uses name/type pairs.
        name=t.name(first,k);++first;
        if(mode=="IN" && t.word(first,"OUT")){mode="INOUT";++first;}
        if(first<end && (t.word(first,"IN") || t.word(first,"OUT") || t.word(first,"INOUT"))){mode=t.text(first++).toUpper();if(mode=="IN" && t.word(first,"OUT")){mode="INOUT";++first;}}
        if(first>=end)fail("例程参数缺少类型");
        int last=end;
        for(int i=first;i<end;++i)if(t.word(i,"DEFAULT") || t.text(i)==":=" || t.text(i)=="="){last=i;break;}
        if(last<=first)fail("例程参数类型不完整");
        const auto type=QString::fromUtf8(t.bytes.mid(t.values[first].begin,t.values[last-1].end-t.values[first].begin)).trimmed();
        types<<type;
        if(names)names->append(name);
        if(modes)modes->append(mode);
    };
    for(int i=begin;i<t.values.size();++i) {
        if(t.text(i)=="(" || t.text(i)=="<" || t.text(i)=="[")++depth;
        if(t.text(i)==")" && depth==0){append(i);return types;}
        if(t.text(i)==")" || t.text(i)==">" || t.text(i)=="]")--depth;
        if(t.text(i)=="," && depth==0){append(i);begin=i+1;}
    }
    append(t.values.size());return types;
}
Header header(const Tokens& t,K k) {
    if(!t.word(0,"CREATE") && !(k==K::SapHana && t.word(0,"ALTER")))fail("例程编辑器需要完整的 CREATE 定义");
    Header h;h.operationBegin=t.values[0].begin;int i=1;
    if(t.word(i,"OR") && t.word(i+1,"REPLACE"))i+=2;
    h.operationEnd=t.values.value(i-1).end;
    if((k==K::Informix || k==K::GBase8s) && t.word(i,"DBA"))++i;
    if(t.word(i,"SECURE"))++i;
    if(t.word(i,"TEMP") || t.word(i,"TEMPORARY"))fail("临时例程请在其查询会话中管理");
    if(t.word(i,"TABLE")){h.table=true;++i;}
    if(t.word(i,"AGGREGATE") || t.word(i,"EXTERNAL"))++i;
    if(t.word(i,"FUNCTION"))h.kind="function";
    else if(t.word(i,"PROCEDURE"))h.kind="procedure";
    else fail("对象定义类型不匹配"+(k==K::Oscar?QString("（源码头部：%1 %2 %3 %4）").arg(t.text(0),t.text(1),t.text(2),t.text(3)):QString{}));
    ++i;if(t.word(i,"IF"))fail("对象设计请使用 CREATE，不使用 IF NOT EXISTS");
    h.begin=t.values.value(i).begin;
    h.parts<<t.name(i,k);h.end=t.values[i].end;
    while(t.text(i+1)=="."){i+=2;h.parts<<t.name(i,k);h.end=t.values[i].end;if(h.parts.size()>3)fail("对象名称层级过多");}
    if(googleSql(k) && h.parts.size()==1 && h.parts[0].contains('.')) {
        const auto raw=h.parts[0].split('.');
        if(raw.size()<2)fail("数据集名称不完整");
        h.parts=raw;
        if(h.parts.size()>3){const auto object=h.parts.takeLast(),schema=h.parts.takeLast();h.parts=QStringList{h.parts.join('.'),schema,object};}
    }
    const int args=++i;if(t.text(args)!="("){if(domestic(k)){for(int j=args;j<t.values.size();++j)if(t.word(j,"IS") || t.word(j,"AS") || t.word(j,"BEGIN")){h.body=j;break;}return h;}fail("例程定义缺少参数列表");}
    int depth=1,close=-1;
    for(++i;i<t.values.size();++i){if(t.text(i)=="(")++depth;else if(t.text(i)==")" && --depth==0){close=i;break;}}
    if(close<0)fail("例程参数列表未闭合");
    const auto signature=QString::fromUtf8(t.bytes.mid(t.values[args].begin,t.values[close].end-t.values[args].begin));
    h.types=parameterTypes(signature,k,&h.names,&h.modes);
    for(i=close+1;i<t.values.size();++i)if((t.word(i,"AS") && !t.word(i-1,"EXECUTE")) || t.word(i,"IS") || t.word(i,"BEGIN") || (k==K::Trino && t.word(i,"RETURN"))){h.body=i;break;}
    return h;
}
void singleDefinition(const Tokens& t,K k,const Header& h) {
    if(k==K::Informix || k==K::GBase8s){
        for(int i=1;i<t.values.size()-1;++i)if(t.word(i,"END") && t.word(i+1,h.kind=="function"?"FUNCTION":"PROCEDURE")){
            for(int j=i+2;j<t.values.size();++j)if(t.text(j)!=";")fail("一次只保存一个 SPL 例程定义");return;
        }
    }
    if((domestic(k) && h.body>=0) || (k==K::BigQuery && h.kind=="procedure") || (k==K::Trino && h.body>=0 && t.word(h.body,"BEGIN"))) {
        QVector<QPair<QString,QString>> blocks;bool started=false,ended=false;
        for(int i=h.body;i<t.values.size();++i) {
            if(ended){if(t.text(i)!=";")fail("对象编辑器一次只保存一个存储过程");continue;}
            if(t.word(i,"BEGIN") && !t.word(i+1,"TRANSACTION")){blocks<<qMakePair(QString("BEGIN"),t.text(i-1)==":"?t.name(i-2,k):QString{});started=true;}
            else if(started && t.word(i,"CASE"))blocks<<qMakePair(QString("CASE"),QString{});
            else if(started && t.word(i,"END")) {
                if(t.word(i+1,"IF") || t.word(i+1,"LOOP") || t.word(i+1,"WHILE") ||
                   t.word(i+1,"REPEAT") || t.word(i+1,"FOR")){++i;continue;}
                if(blocks.isEmpty())fail("存储过程块结构不完整");
                const auto block=blocks.takeLast();
                if(t.word(i+1,"CASE")){if(block.first!="CASE")fail("CASE 块结构不完整");++i;}
                else if(!block.second.isEmpty() && t.text(i+1).compare(block.second,Qt::CaseInsensitive)==0)++i;
                else if(domestic(k) && blocks.isEmpty() && t.text(i+1).compare(h.parts.last(),Qt::CaseInsensitive)==0)++i;
                ended=blocks.isEmpty();
            }
        }
        if(!started || !ended)fail("存储过程需要完整的 BEGIN / END 主体");
        return;
    }
    if(googleSql(k) || k==K::Trino) {
        std::string error;
        if(!sql::isSingleStatement(t.lexical.toStdString(),dialect(k),error))fail(QString::fromStdString(error));
    } else if(sql::splitStatements(t.lexical.toStdString(),dialect(k)).size()!=1)
        fail("对象编辑器一次只保存一个完整例程");
}
QString signatureKey(const QStringList& types){return "("+types.join(", ")+")";}
QString snowflakeSignature(QStringList types) {
    static const QHash<QString,QString> aliases{
        {"DECIMAL","NUMBER"},{"DEC","NUMBER"},{"NUMERIC","NUMBER"},{"FIXED","NUMBER"},
        {"INT","NUMBER"},{"INTEGER","NUMBER"},{"BIGINT","NUMBER"},{"SMALLINT","NUMBER"},{"TINYINT","NUMBER"},{"BYTEINT","NUMBER"},
        {"DOUBLE","FLOAT"},{"DOUBLE PRECISION","FLOAT"},{"REAL","FLOAT"},{"FLOAT4","FLOAT"},{"FLOAT8","FLOAT"},
        {"STRING","VARCHAR"},{"TEXT","VARCHAR"},{"CHAR","VARCHAR"},{"CHARACTER","VARCHAR"},
        {"CHARACTER VARYING","VARCHAR"},{"NCHAR","VARCHAR"},{"NVARCHAR","VARCHAR"},{"NVARCHAR2","VARCHAR"},{"VARBINARY","BINARY"}};
    for(auto& type:types) {
        if(type.contains('"'))continue;
        type=type.toUpper().simplified();
        type.remove(QRegularExpression("\\s*\\(\\s*[0-9]+(?:\\s*,\\s*[0-9]+)?\\s*\\)"));
        type=aliases.value(type,type);
    }
    return signatureKey(types);
}
QString checkedSignature(const QString& signature,K k) {
    if(signature.size()>8192)fail("例程参数签名过长");
    const auto bytes=signature.toUtf8();const auto parsed=sql::lex(bytes.toStdString(),dialect(k));
    if(!parsed.diagnostics.empty() || parsed.tokens.size()<2)fail("例程参数签名无效");
    int depth=0;
    for(std::size_t i=0;i<parsed.tokens.size();++i) {
        const auto& token=parsed.tokens[i];const auto text=bytes.mid(token.begin,token.end-token.begin);
        if(token.kind==sql::TokenKind::Comment || token.kind==sql::TokenKind::String || text==";")fail("例程参数签名无效");
        if(text=="(")++depth;
        if(text==")"){if(--depth<0 || (depth==0 && i+1!=parsed.tokens.size()))fail("例程参数签名无效");}
        if(i==0 && text!="(")fail("例程参数签名无效");
    }
    if(depth!=0 || bytes.mid(parsed.tokens.back().begin,1)!=")")fail("例程参数签名无效");
    return signature;
}
QString normalizedType(QString s){s=s.toUpper().simplified();s.remove(QRegularExpression("\\s*([(),<>])\\s*"));return s;}
QString oscarSignature(QStringList types) {
    static const QHash<QString,QString> aliases{{"VARCHAR","CHARACTER VARYING"},{"CHAR","CHARACTER"},{"INT","INTEGER"},{"INT4","INTEGER"},{"INT8","BIGINT"},{"INT2","SMALLINT"},{"BOOL","BOOLEAN"},{"FLOAT8","DOUBLE PRECISION"},{"FLOAT4","REAL"},{"DECIMAL","NUMERIC"}};
    for(auto& type:types){if(type.contains('"')){const Tokens t(type,K::Oscar);QStringList parts;for(int i=0;i<t.values.size();++i)parts<<((t.values[i].kind==sql::TokenKind::Word)?t.text(i).toUpper():t.text(i));type=parts.join(' ');continue;}type=type.toUpper().simplified();for(auto i=aliases.cbegin();i!=aliases.cend();++i)type.replace(QRegularExpression("\\b"+i.key()+"\\b"),i.value());type.replace(QRegularExpression("\\s*([(),<>])\\s*"),"\\1");}
    return signatureKey(types);
}
QString oscarSignature(const QString& key) {
    // Reuse the declaration lexer so nested precision/scale commas remain inside types.
    const Tokens t(key,K::Oscar);QStringList types;int start=1,depth=0;
    for(int i=1;i<t.values.size();++i){if(t.text(i)=="(")++depth;else if(t.text(i)==")" && depth>0)--depth;else if(t.text(i)=="," || t.text(i)==")"){if(depth)continue;if(i>start)types<<QString::fromUtf8(t.bytes.mid(t.values[start].begin,t.values[i-1].end-t.values[start].begin));start=i+1;}}
    return oscarSignature(types);
}
QString trinoSignature(QStringList types) {
    for(auto& type:types) {const auto word=type.simplified().toLower();if(word=="int")type="integer";else if(word=="double precision")type="double";}
    return signatureKey(types);
}
QString snowInfo(const ConnectionProfile& p,const CatalogNode& n,const QString& view) {
    return q(database(p,n),p.driver)+".INFORMATION_SCHEMA."+view;
}
QString bigInfo(const ConnectionProfile& p,const CatalogNode& n,const QString& view) {
    return bigQueryInfo(p,n,view);
}
QString objectKeyword(const CatalogNode& n) {
    return n.kind=="procedure"?"PROCEDURE":n.tableProperties.value("routineType").toString()=="TABLE FUNCTION"?"TABLE FUNCTION":"FUNCTION";
}
void addParameter(SourceDefinition& d,const QString& name,const QString& mode,const QString& type) {
    auto n=d.node;n.kind="parameter";n.name=name.isEmpty()?"RETURN":name;n.detail=mode+" "+type;n.expandable=false;d.parameters<<n;
}
QString domesticScope(const ConnectionProfile& p,const CatalogNode& n){return transwarp(p.driver)?(n.schema.isEmpty()?database(p,n):n.schema):n.schema;}
QString domesticSource(QString text){text=text.trimmed();if(text.endsWith("\n/"))text.chop(2);if(!text.startsWith("CREATE",Qt::CaseInsensitive))text="CREATE OR REPLACE "+text;return text.trimmed();}
QString oscarSource(Database& db,const ConnectionProfile& p,const QString& scope,const QString& name,const QString& oid,QString body,const Cancellation& c,QJsonObject* context=nullptr){
    if (context) (*context)["oscarOid"]=oid;
    if(body.trimmed().startsWith("CREATE",Qt::CaseInsensitive) || body.trimmed().startsWith("FUNCTION",Qt::CaseInsensitive) || body.trimmed().startsWith("PROCEDURE",Qt::CaseInsensitive))return domesticSource(body);
    const auto metadata=run(db,"SELECT p.oid,p.proisfunc,p.prosecdef,p.provolatile,p.proisstrict,p.proretset,p.properties,p.pronargs,p.proowner FROM sys_proc p JOIN sys_namespace n ON n.oid=p.pronamespace WHERE n.nspname="+lit(scope)+" AND p.proname="+lit(name)+" AND p.proisagg=false AND p.oid="+lit(oid),c,2);
    if(metadata.rows.size()!=1)fail("神通例程的源码或原生目录不唯一，请选择无歧义的对象");
    const auto& row=metadata.rows[0];const bool function=row[1].toInt()==1;
    if(context)*context={{"oscarOid",row[0].toString()},{"oscarOwner",row.value(8).toString()}};
    if((row[1].toInt()!=0 && row[1].toInt()!=1) || row[4].toBool() || row[5].toBool() || row[6].toInt()!=0)fail("此神通例程包含当前编辑器无法完整还原的扩展属性，请使用专用 SQL 管理");
    const auto args=run(db,"SELECT a.paramname,a.paraminout,a.position,format_type(a.paramtyp,a.typmod),a.paramdefault,a.nullable,a.typowner,a.typname,a.typsubname,a.isnull FROM sys_proc_params a WHERE a.procoid="+lit(row[0].toString())+" AND a.level=0 ORDER BY a.sequence",c);
    QStringList declarations;QString result;int count=0;
    for(const auto& arg:args.rows){auto type=arg[3].toString();if(!arg[7].toString().isEmpty())type=(arg[6].toString().isEmpty()?QString{}:q(arg[6].toString(),p.driver)+".")+q(arg[7].toString(),p.driver)+(arg[8].toString().isEmpty()?QString{}:"."+q(arg[8].toString(),p.driver));
        if(type.isEmpty())fail("神通例程参数类型不完整");if(arg[2].toInt()==0 || arg[1].toInt()==5){result=type;continue;}
        const auto mode=arg[1].toInt();if(mode<1 || mode>3 || arg[0].toString().isEmpty())fail("神通例程参数模式或名称不完整");
        auto declaration=q(arg[0].toString(),p.driver)+QString(mode==1?" IN ":mode==2?" OUT ":" IN OUT ")+type;
        if(!arg[5].toBool())declaration+=" NOT NULL";
        if(arg.value(9).toBool())declaration+=" DEFAULT NULL";else if(!arg[4].isNull())declaration+=" DEFAULT CAST("+lit(arg[4].toString())+" AS "+type+")";declarations<<declaration;++count;
    }
    if(count!=row[7].toInt() || (function && result.isEmpty()))fail("神通例程参数或返回类型未完整读取");
    return "CREATE OR REPLACE "+QString(function?"FUNCTION ":"PROCEDURE ")+q(scope,p.driver)+"."+q(name,p.driver)+"("+declarations.join(", ")+")"+(function?" RETURN "+result:QString{})+
        (row[2].toBool()?" AUTHID DEFINER":" AUTHID CURRENT_USER")+(row[3].toString()=="i"?" DETERMINISTIC":"")+"\nAS\n"+body.trimmed();
}
QVector<QString> domesticSources(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c,bool folder,QJsonObject* context=nullptr){
    const auto scope=domesticScope(p,n);if(scope.isEmpty())fail("请选择对象所属的 Schema 或数据库");
    QVector<QString> definitions;
    if(p.driver==K::Oscar){
        // ALL_SOURCE omits the source OID and can report the current user as owner.
        // Join native source to the owning procedure so overloads and schemas stay distinct.
        const auto rows=run(db,"SELECT p.proname,s.lineno,s.text,p.oid FROM sys_proc p JOIN sys_namespace ns ON ns.oid=p.pronamespace JOIN sys_source s ON s.oid=p.oid WHERE ns.nspname="+lit(scope)+" AND p.proisagg=false AND p.proisfunc="+QString(n.kind=="function" || n.kind=="functions"?"1":"0")+(folder?QString{}:" AND p.proname="+lit(n.object))+" ORDER BY p.proname,p.oid,s.lineno",c,50000);
        QString previous,name,text;int line=1;QHash<QString,QSet<QString>> overloads;
        for(const auto& row:rows.rows)overloads[row[0].toString()].insert(row[3].toString());
        const auto append=[&]{if(text.isEmpty())return;QJsonObject nativeContext;
            const auto source=oscarSource(db,p,scope,name,previous,text,c,&nativeContext);const Tokens t(source,p.driver);const auto h=header(t,p.driver);
            if(!folder && !n.key.isEmpty() && oscarSignature(h.types)!=oscarSignature(n.key))return;
            nativeContext["routineOverloads"]=int(overloads.value(name).size());if(context)*context=nativeContext;definitions<<source;
        };
        for(const auto& row:rows.rows){if(previous!=row[3].toString()){append();previous=row[3].toString();name=row[0].toString();text.clear();line=1;}if(previous.isEmpty() || row.value(1).toInt()!=line++ || row.value(2).isNull())fail("神通例程源码行或对象 ID 不完整，请刷新后重试");text+=row[2].toString();}
        append();
    }else{
        const bool procedure=n.kind=="procedure" || n.kind=="procedures";
        const auto table=transwarp(p.driver)?QString(procedure?"system.procedures_v":"system.functions_v"):QString("INFORMATION_SCHEMA.ROUTINES");
        const auto name=transwarp(p.driver)?QString(procedure?"procedure_name":"function_name"):QString("SPECIFIC_NAME");
        const auto rows=run(db,"SELECT "+QString(transwarp(p.driver)?"full_text":"ROUTINE_DEFINITION")+" FROM "+table+" WHERE "+(transwarp(p.driver)?"LOWER(database_name)":"SPECIFIC_SCHEMA")+"="+(transwarp(p.driver)?"LOWER("+lit(scope)+")":lit(scope))+
            (transwarp(p.driver)?QString{}:" AND ROUTINE_TYPE="+lit(procedure?"PROCEDURE":"FUNCTION"))+(folder?QString{}:" AND "+(transwarp(p.driver)?"LOWER("+name+")=LOWER("+lit(n.object)+")":name+"="+lit(n.object)))+" ORDER BY "+name,c);
        for(const auto& row:rows.rows)if(!row[0].toString().trimmed().isEmpty())definitions<<domesticSource(row[0].toString());
    }
    return definitions;
}
void domesticParameters(SourceDefinition& d,const ConnectionProfile& p,const Header& h,const Tokens& t){
    for(int i=0;i<h.names.size();++i)addParameter(d,h.names[i],h.modes.value(i,"IN"),h.types[i]);
    if(d.node.kind!="function")return;
    int depth=0;bool parameters=false;
    for(int i=0;i<t.values.size();++i){if(int(t.values[i].begin)<h.end)continue;
        if(t.text(i)=="("){++depth;parameters=true;}else if(t.text(i)==")")--depth;
        else if(depth==0 && (parameters || h.names.isEmpty()) && (t.word(i,"RETURN") || t.word(i,"RETURNS") || t.word(i,"RETURNING"))){
            const auto begin=i+1;int end=begin,typeDepth=0;
            for(;end<t.values.size();++end){if(t.text(end)=="(")++typeDepth;if(t.text(end)==")")--typeDepth;
                if(typeDepth==0 && (t.word(end,"IS") || t.word(end,"AS") || t.word(end,"BEGIN") || t.word(end,"AUTHID") || t.word(end,"DETERMINISTIC") || t.word(end,"LANGUAGE") || t.word(end,"SPECIFIC") || t.word(end,"PIPELINED") || t.text(end)==";"))break;}
            if(end>begin)addParameter(d,"RETURN","RETURN",QString::fromUtf8(t.bytes.mid(t.values[begin].begin,t.values[end-1].end-t.values[begin].begin)));return;
        }
    }
    Q_UNUSED(p);
}
bool informix(K k){return k==K::Informix || k==K::GBase8s;}
bool informixOracleUrl(const ConnectionProfile& p){return gbase8sOracleMode(p);}
QString trimCatalogName(QString value){while(value.endsWith(' '))value.chop(1);return value;}
QString informixText(Database& db,const QString& id,const QString& key,const Cancellation& c){
    const auto rows=run(db,"SELECT seqno,data FROM sysprocbody WHERE procid="+id+" AND datakey="+lit(key)+" ORDER BY seqno",c,50000);QString text;int next=-1;
    for(const auto& row:rows.rows){const int sequence=row[0].toInt();if(next<0){if(sequence!=0 && sequence!=1)fail("例程源码起始分片不完整");next=sequence;}if(sequence!=next++)fail("例程源码分片不完整");auto part=row[1].toString();while(part.endsWith(QChar(0)))part.chop(1);if(part.contains(QChar(0)))fail("例程源码含无效空字符");text+=part;if(text.toUtf8().size()>4*1024*1024)fail("例程源码超过 4 MB");}return text;
}
QueryResult informixMetadata(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c,bool folder=false){
    if(n.schema.isEmpty())fail("请选择例程所属用户 / Schema");if(!folder && !n.key.isEmpty() && !QRegularExpression("^[1-9][0-9]{0,9}$").match(n.key).hasMatch())fail("例程 ID 无效，请刷新目录");
    // GBase 8s JDBC can misread the catalog's fixed-width routine names and subsequent columns.
    const auto names=p.driver==K::GBase8s ?
        QString("CAST(p.procname AS LVARCHAR(128)),p.owner,CAST(p.specificname AS LVARCHAR(128))") :
        QString("p.procname,p.owner,p.specificname");
    return run(db,"SELECT p.procid,"+names+",p.langid,p.mode,p.numargs FROM sysprocedures p WHERE p.owner="+lit(n.schema)+" AND p.isproc="+lit(n.kind=="procedure" || n.kind=="procedures"?"t":"f")+" AND p.internal='f'"+(p.driver==K::GBase8s?" AND p.type=0 AND p.belongid=0":QString{})+(folder?QString{}:n.key.isEmpty()?" AND p.procname="+lit(n.object):" AND p.procid="+n.key)+" ORDER BY p.procname,p.procid",c);
}
SourceDefinition readInformixRoutine(Database& db,const ConnectionProfile& p,const CatalogNode& requested,const Cancellation& c){
    const auto metadata=informixMetadata(db,p,requested,c);SourceDefinition selected;const auto session=run(db,"SELECT USER FROM systables WHERE tabid=1",c,1);if(session.rows.size()!=1)fail("无法确认当前例程用户");const auto currentUser=trimCatalogName(session.rows[0][0].toString());
    for(const auto& row:metadata.rows){
        if(row[1].toString()!=requested.object)fail("例程 ID 对应的名称已变化，请刷新目录");SourceDefinition d;d.exists=true;d.node=requested;d.node.key=row[0].toString();d.creationContext={{"informixProcid",d.node.key},{"owner",trimCatalogName(row[2].toString())},{"specificName",trimCatalogName(row[3].toString())},{"mode",row[5].toString()},{"sessionUser",currentUser}};d.node.tableProperties["informixSessionUser"]=currentUser;d.node.tableProperties["informixSpecificName"]=trimCatalogName(row[3].toString());d.creationContext["informixArgumentCount"]=row[6].toInt();
        if(row[4].toInt()!=2){d.creationContext["language"]="外部例程";d.creationContext["readOnlyDefinition"]=true;d.creationContext["readOnlyReason"]="当前例程由外部语言实现；此页仅显示目录属性，不能用不完整源码重建。";d.sql="-- "+d.creationContext["readOnlyReason"].toString();}
        else{
            d.sql=informixText(db,d.node.key,"T",c);if(d.sql.trimmed().isEmpty())fail("无权读取完整 SPL / PL/SQL 源码");const Tokens t(d.sql,p.driver);const auto h=header(t,p.driver);
            bool legacy=false;for(int i=0;i<t.values.size();++i)legacy|=t.word(i,"RETURNING");if((h.kind!=requested.kind && !(requested.kind=="function" && h.kind=="procedure" && legacy)) || h.parts.last()!=requested.object || (h.parts.size()>1 && h.parts[h.parts.size()-2]!=requested.schema))fail(QString("例程源码与目录身份不一致：目录 %1 %2.%3，源码 %4 %5").arg(requested.kind,requested.schema,requested.object,h.kind,h.parts.join('.')));if(h.types.size()!=row[6].toInt())fail("例程参数声明未完整读取");d.creationContext["informixSourceKind"]=h.kind;
            const auto signature=signatureKey(h.types);if(requested.key.isEmpty() && !requested.tableProperties.value("routineIdentitySignature").toString().isEmpty() && normalizedType(signature)!=normalizedType(requested.tableProperties.value("routineIdentitySignature").toString()))continue;
            d.node.detail=h.types.join(", ");d.node.tableProperties["informixSignature"]=signature;d.creationContext["informixSignature"]=signature;d.creationContext["informixModes"]=h.modes.join(',');
            bool spl=false;for(int i=0;i<t.values.size();++i)if(t.word(i,"RETURNING") || (t.word(i,"END") && (t.word(i+1,"FUNCTION") || t.word(i+1,"PROCEDURE"))))spl=true;
            d.creationContext["informixOracleSyntax"]=!spl;d.creationContext["language"]=spl?"SPL":"PL/SQL";domesticParameters(d,p,h,t);
            if(!informixText(db,d.node.key,"A",c).trimmed().isEmpty()){d.creationContext["readOnlyDefinition"]=true;d.creationContext["readOnlyReason"]="此例程另有 ALTER ROUTINE 修改器；当前不能完整还原这些属性，源码仅供查看。";}
        }
        if(selected.exists)fail("此名称存在多个重载，请刷新目录并选择精确例程 ID");selected=std::move(d);
    }
    if(!selected.exists)fail("例程不存在或对象 ID 已变化，请刷新目录");return selected;
}
using RoutineGrants=QMap<QString,QString>;
RoutineGrants informixGrants(Database& db,const SourceDefinition& d,const Cancellation& c){
    const auto rows=run(db,"SELECT grantee,grantor,procauth FROM sysprocauth WHERE procid="+d.node.key+" ORDER BY grantee,grantor",c);RoutineGrants grants;
    for(const auto& row:rows.rows){const auto grantor=trimCatalogName(row[1].toString()),grantee=trimCatalogName(row[0].toString()),auth=trimCatalogName(row[2].toString());if(grantor!=d.creationContext["owner"].toString() || (auth!="e" && auth!="E") || grants.contains(grantee))fail("此例程的授权链无法完整保留，已取消重建");grants[grantee]=auth;}return grants;
}
void restoreInformixGrants(Database& db,const ConnectionProfile& p,const SourceDefinition& d,const RoutineGrants& wanted,const Cancellation& c){
    const auto current=informixGrants(db,d,c);const auto object=d.node.kind.toUpper()+" "+qualified(p,d.node)+d.creationContext["informixSignature"].toString();
    const auto grantee=[&](const QString& name){return name.compare("public",Qt::CaseInsensitive)==0?QString("PUBLIC"):q(name,p.driver);};
    for(auto i=current.cbegin();i!=current.cend();++i)if(!wanted.contains(i.key()) || wanted.value(i.key())!=i.value())run(db,"REVOKE EXECUTE ON "+object+" FROM "+grantee(i.key()),c);
    for(auto i=wanted.cbegin();i!=wanted.cend();++i)if(!current.contains(i.key()) || current.value(i.key())!=i.value())run(db,"GRANT EXECUTE ON "+object+" TO "+grantee(i.key())+(i.value()=="E"?" WITH GRANT OPTION":""),c);
}
QString informixCreation(const QString& input,const ConnectionProfile& p,const CatalogNode& n,bool replace){const Tokens t(input,p.driver);const auto h=header(t,p.driver);auto bytes=t.bytes;bytes.replace(h.begin,h.end-h.begin,qualified(p,n).toUtf8());bytes.replace(h.operationBegin,h.operationEnd-h.operationBegin,replace?"CREATE OR REPLACE":"CREATE");return QString::fromUtf8(bytes);}
SourceDesignResult applyInformixRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& requested,const QString& input,bool remove,const Cancellation& c){
    SourceDesignResult out;out.definition=before;std::unique_ptr<Database> db;bool transaction=false,commitAttempted=false,attempted=false,changed=false;RoutineGrants grants;
    const bool oracle=before.exists?before.creationContext["informixOracleSyntax"].toBool():informixOracleUrl(p);
    try{
        vendorRoutineChangeSql(p,before,requested,input,remove);
        if(!remove && before.creationContext["readOnlyDefinition"].toBool())fail(before.creationContext["readOnlyReason"].toString());
        db=connectDatabase(p);
        if (p.driver==K::Informix) {
            const auto target=requested.database.isEmpty()?informixDatabase(*db,c):requested.database;
            if (!informixLoggedDatabase(*db,target,c)) fail("Informix SPL 例程编辑需要启用日志的目标数据库。");
            if (oracle) fail("Informix SPL 例程缺少可验证的事务定义。");
        }
        const auto scope=run(*db,"SELECT USER FROM systables WHERE tabid=1",c,1);if(scope.rows.size()!=1 || trimCatalogName(scope.rows[0][0].toString())!=requested.schema)fail("请以例程所属用户连接后修改，避免无 Schema 的 DDL 指向其他对象");if(!oracle){const auto r=db->transaction(TransactionAction::Begin,c);if(!r.error.isEmpty() || r.cancelled)fail(r.cancelled?QString("操作已停止"):r.error);transaction=true;}
        if(before.exists){const auto fresh=readInformixRoutine(*db,p,before.node,c);if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)fail("例程已被其他会话修改，请重新读取后核对");if(!remove)grants=informixGrants(*db,fresh,c);}
        attempted=true;
        if(remove || (before.exists && !oracle)){run(*db,vendorRoutineDropSql(p,before.node),c);changed=true;}
        if(!remove){run(*db,informixCreation(input,p,requested,before.exists && oracle),c);changed=true;auto n=requested;n.key.clear();const Tokens t(input,p.driver);n.tableProperties["routineIdentitySignature"]=signatureKey(header(t,p.driver).types);out.definition=readInformixRoutine(*db,p,n,c);if(before.exists)restoreInformixGrants(*db,p,out.definition,grants,c);}
        if(transaction){commitAttempted=true;const auto r=db->transaction(TransactionAction::Commit,c);if(!r.error.isEmpty() || r.cancelled)fail(r.cancelled?QString("操作已停止"):r.error);transaction=false;}
        out.applied=true;out.deleted=remove;out.definition.exists=!remove;
    }catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=c->load();
        if(transaction && db){try{const auto r=db->transaction(TransactionAction::Rollback,cancellation());out.rolledBack=r.error.isEmpty() && !r.cancelled && !commitAttempted;}catch(const std::exception& recovery){out.warning="回滚未能确认："+QString::fromUtf8(recovery.what());}out.partial=!out.rolledBack;}
        else if(oracle && attempted && before.exists && !remove){
            try{if(!db || !db->healthy()){out.partial=true;db=connectDatabase(p);}run(*db,informixCreation(before.sql,p,before.node,true),cancellation());auto n=before.node;n.key.clear();n.tableProperties["routineIdentitySignature"]=before.creationContext["informixSignature"].toString();const auto restored=readInformixRoutine(*db,p,n,cancellation());restoreInformixGrants(*db,p,restored,grants,cancellation());out.definition=restored;out.restored=true;if(restored.node.key!=before.node.key){out.partial=true;out.warning="原定义已恢复，服务器为例程分配了新 ID，请从导航树重新打开后继续编辑。";}}catch(const std::exception& recovery){out.partial=true;out.warning="恢复原例程失败："+QString::fromUtf8(recovery.what());}
        }else out.partial=changed || (attempted && (out.cancelled || !db || !db->healthy()));
    }return out;
}
QString xuguRoutinePredicate(const CatalogNode& n,bool folder){
    return " FROM ALL_PROCEDURES p JOIN ALL_SCHEMAS s ON s.DB_ID=p.DB_ID AND s.SCHEMA_ID=p.SCHEMA_ID WHERE p.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME="+lit(n.schema)+" AND p.RET_TYPE IS "+QString(n.kind=="procedure" || n.kind=="procedures"?"":"NOT ")+"NULL AND p.IS_SYS=FALSE"+(folder?QString{}:n.key.isEmpty()?" AND p.PROC_NAME="+lit(n.object):" AND p.PROC_ID="+lit(n.key));
}
SourceDefinition xuguDefinition(const ConnectionProfile& p,const CatalogNode& requested,const QVector<QVariant>& row){
    SourceDefinition d;d.exists=true;d.node=requested;d.sql=row[0].toString();d.node.key=row[1].toString();
    if(d.sql.trimmed().isEmpty())fail("无权读取完整虚谷例程源码");const Tokens t(d.sql,p.driver);const auto h=header(t,p.driver);
    if(h.kind!=requested.kind || h.parts.last()!=requested.object || (h.parts.size()>1 && h.parts[h.parts.size()-2]!=requested.schema))fail("虚谷例程源码与目录身份不一致");
    d.node.detail=h.types.join(", ");d.creationContext={{"xuguOid",d.node.key},{"status",row[2].toString()},{"language",row[3].toString()},{"tableFunction",row[4].toString().compare("T",Qt::CaseInsensitive)==0 || row[4].toString().compare("true",Qt::CaseInsensitive)==0 || row[4].toString()=="1"},{"comment",row[5].toString()},{"xuguSignature",signatureKey(h.types)},{"xuguModes",h.modes.join(',')}};domesticParameters(d,p,h,t);return d;
}
SourceDefinition readXuguRoutine(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c){
    const auto rows=run(db,"SELECT TO_CHAR(p.DEFINE),p.PROC_ID,p.VALID,p.LANGUAGE,p.PIPELINED,p.COMMENTS"+xuguRoutinePredicate(n,false),c,2);if(rows.rows.size()!=1)fail("虚谷例程不存在或对象 ID 已变化，请刷新目录");return xuguDefinition(p,n,rows.rows[0]);
}
} // namespace

bool usesVendorRoutines(K k){return domestic(k) || k==K::Trino || k==K::Snowflake || k==K::SapHana || k==K::BigQuery || k==K::Spanner;}
QString snowflakeCatalogSignature(const QString& arguments) {
    return snowflakeSignature(parameterTypes(arguments,K::Snowflake));
}
CatalogResult loadVendorRoutines(Database& db,const ConnectionProfile& p,const CatalogNode& folder,const Cancellation& c) {
    CatalogResult out;
    if(isRoutineObject(folder.kind)){auto n=folder;n.kind="parameters";n.name="参数";n.tableProperties["routineKind"]=folder.kind;out.nodes<<n;return out;}
    if(folder.kind=="parameters"){auto n=folder;n.kind=n.tableProperties.value("routineKind",QString("function")).toString();out.nodes=readVendorRoutine(db,p,n,c).parameters;return out;}
    const bool procedure=folder.kind=="procedures";QString sql;
    if(p.driver==K::XuguDb){
        const auto rows=run(db,"SELECT TO_CHAR(p.DEFINE),p.PROC_ID,p.VALID,p.LANGUAGE,p.PIPELINED,p.COMMENTS,p.PROC_NAME"+xuguRoutinePredicate(folder,true)+" ORDER BY p.PROC_NAME,p.PROC_ID",c);
        for(const auto& row:rows.rows){auto n=folder;n.kind=procedure?"procedure":"function";n.object=n.name=row[6].toString();n.key=row[1].toString();n.expandable=true;n.tableProperties["routineKind"]=n.kind;const auto d=xuguDefinition(p,n,row);n.detail=d.node.detail;out.nodes<<n;}return out;
    }
    if(informix(p.driver)){
        for(const auto& row:informixMetadata(db,p,folder,c,true).rows){auto n=folder;n.kind=procedure?"procedure":"function";n.key=row[0].toString();n.object=n.name=row[1].toString();n.detail=QString("%1 个参数 · ID %2").arg(row[6].toInt()).arg(n.key);n.expandable=true;n.tableProperties["routineKind"]=n.kind;
            if(row[4].toInt()==2){
                try{auto d=readInformixRoutine(db,p,n,c);n.detail=d.node.detail;n.tableProperties=d.node.tableProperties;}
                catch(const std::exception& e){if(c->load() || !db.healthy())throw;n.tableProperties["routineDefinitionWarning"]=QString::fromUtf8(e.what());n.detail+=" · 完整定义不可用";}
            }out.nodes<<n;}return out;
    }
    if(p.driver==K::Oscar){
        // Listing must remain usable even when an individual source cannot be reconstructed.
        const auto scope=domesticScope(p,folder);if(scope.isEmpty())fail("请选择对象所属的 Schema");
        const auto metadata=run(db,"SELECT p.proname,p.oid,a.paraminout,a.position,format_type(a.paramtyp,a.typmod),a.typowner,a.typname,a.typsubname FROM sys_proc p JOIN sys_namespace ns ON ns.oid=p.pronamespace LEFT JOIN sys_proc_params a ON a.procoid=p.oid AND a.level=0 WHERE ns.nspname="+lit(scope)+" AND p.proisagg=false AND p.proisfunc="+QString(procedure?"0":"1")+" AND EXISTS(SELECT 1 FROM sys_source s WHERE s.oid=p.oid) ORDER BY p.proname,p.oid,a.sequence",c,50000);
        QString oid;QStringList types;
        const auto finish=[&]{if(oid.isEmpty())return;auto& node=out.nodes.last();node.key=signatureKey(types);node.detail=types.join(", ");};
        for(const auto& row:metadata.rows){
            if(row[1].toString()!=oid){finish();oid=row[1].toString();types.clear();if(oid.isEmpty())fail("神通例程对象 ID 不完整");auto n=folder;n.kind=procedure?"procedure":"function";n.name=n.object=row[0].toString();n.schema=scope;n.expandable=true;n.tableProperties["routineKind"]=n.kind;out.nodes<<n;}
            if(row[2].isNull() || row[2].toInt()==5 || row[3].toInt()==0)continue;
            auto type=row[4].toString();if(!row[6].toString().isEmpty())type=(row[5].toString().isEmpty()?QString{}:q(row[5].toString(),p.driver)+".")+q(row[6].toString(),p.driver)+(row[7].toString().isEmpty()?QString{}:"."+q(row[7].toString(),p.driver));
            if(type.isEmpty())fail("神通例程参数类型不完整");types<<type;
        }
        finish();QHash<QString,int> counts;for(const auto& n:out.nodes)++counts[n.object];for(auto& n:out.nodes)n.tableProperties["routineOverloads"]=counts.value(n.object);return out;
    }
    if(domestic(p.driver)){
        const auto definitions=domesticSources(db,p,folder,c,true);
        for(const auto& text:definitions){const Tokens t(text,p.driver);const auto h=header(t,p.driver);if(h.kind!=(procedure?"procedure":"function"))continue;
            auto n=folder;n.kind=h.kind;n.object=n.name=h.parts.last();n.schema=domesticScope(p,folder);n.key=transwarp(p.driver) || p.driver==K::Oscar?signatureKey(h.types):QString{};n.detail=h.types.join(", ");n.expandable=true;n.tableProperties["routineKind"]=n.kind;out.nodes<<n;}
        if(transwarp(p.driver) || p.driver==K::Oscar){QHash<QString,int> counts;for(const auto& n:out.nodes)++counts[n.object];for(auto& n:out.nodes)n.tableProperties["routineOverloads"]=counts.value(n.object);}
        return out;
    }
    if(p.driver==K::Trino) {
        if(procedure)return out;
        const auto r=run(db,"SHOW FUNCTIONS FROM "+q(database(p,folder),p.driver)+"."+q(folder.schema,p.driver),c);
        for(const auto& row:r.rows) {
            auto n=folder;n.kind="function";n.name=n.object=row[0].toString();n.detail=row[2].toString();n.key="("+n.detail+")";n.comment=row.value(5).toString();n.expandable=true;
            n.tableProperties["routineKind"]="function";out.nodes<<n;
        }
        return out;
    }
    if(p.driver==K::Spanner) {
        if(procedure)return out;
        // Older services/emulators expose UDF DDL before adding ROUTINES views.
        for(const auto& text : readSpannerDatabaseDdl(db,c)) {
            if(!spannerFunctionDdl(text))continue;
            const Tokens t(text,p.driver);const auto h=header(t,p.driver);
            if(h.parts.size()!=2 || h.parts[0]!=folder.schema)continue;
            auto n=folder;n.kind="function";n.name=n.object=h.parts[1];n.key.clear();n.detail=h.types.join(", ");n.expandable=true;
            n.tableProperties["routineKind"]="function";n.tableProperties["routineType"]="FUNCTION";out.nodes<<n;
        }
        return out;
    } else if(p.driver==K::Snowflake)sql="SELECT "+QString(procedure?"PROCEDURE_NAME":"FUNCTION_NAME")+
        ",ARGUMENT_SIGNATURE,COMMENT FROM "+snowInfo(p,folder,procedure?"PROCEDURES":"FUNCTIONS")+" WHERE "+
        (procedure?"PROCEDURE_SCHEMA":"FUNCTION_SCHEMA")+"="+snowflakeLiteral(folder.schema)+" ORDER BY 1,2";
    else if(p.driver==K::SapHana)sql="SELECT "+QString(procedure?"PROCEDURE_NAME,PROCEDURE_OID":"FUNCTION_NAME,FUNCTION_OID")+
        ",IS_VALID FROM SYS."+QString(procedure?"PROCEDURES":"FUNCTIONS")+" WHERE SCHEMA_NAME="+lit(folder.schema)+" ORDER BY 1";
    else {
        db.setQuerySchema(folder.schema,c);
        sql="SELECT routine_name,routine_type,routine_body FROM "+bigInfo(p,folder,"ROUTINES")+" WHERE "+
            (procedure?"routine_type='PROCEDURE'":"routine_type!='PROCEDURE'")+" ORDER BY routine_name";
    }
    const auto rows=run(db,sql,c);
    for(const auto& row:rows.rows) {
        auto n=folder;n.kind=procedure?"procedure":"function";n.name=n.object=row.value(0).toString();n.expandable=true;
        n.key.clear();n.detail.clear();
        if(p.driver==K::Snowflake){n.detail=row.value(1).toString();if(n.detail.startsWith('(') && n.detail.endsWith(')'))n.detail=n.detail.mid(1,n.detail.size()-2);n.key=snowflakeSignature(parameterTypes(row.value(1).toString(),p.driver));n.comment=row.value(2).toString();}
        else if(p.driver==K::SapHana){n.key=row.value(1).toString();n.tableProperties["routineIdentityLabel"]="OID "+n.key;n.tableProperties["status"]=row.value(2).toString();}
        else {n.tableProperties["routineType"]=row.value(1).toString();n.detail=row.value(2).toString();}
        n.tableProperties["routineKind"]=n.kind;out.nodes<<n;
    }
    return out;
}
QString vendorRoutineTemplate(const ConnectionProfile& p,const CatalogNode& n) {
    const auto name=qualified(p,n);
    if(informix(p.driver) && !informixOracleUrl(p))return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value INTEGER)\nRETURNING INTEGER;\n    RETURN p_value;\nEND FUNCTION;":"CREATE PROCEDURE "+name+"(p_value INTEGER);\n    DEFINE v_value INTEGER;\n    LET v_value=p_value;\nEND PROCEDURE;";
    if(domestic(p.driver))return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value IN INTEGER) RETURN INTEGER\nAS\nBEGIN\n    RETURN p_value;\nEND;":"CREATE PROCEDURE "+name+"(p_value IN INTEGER)\nAS\nBEGIN\n    NULL;\nEND;";
    if(p.driver==K::Trino)return "CREATE FUNCTION "+name+"(p_value integer)\nRETURNS integer\nRETURN p_value;";
    if(googleSql(p.driver)) {
        if (n.kind=="function") return n.tableProperties.value("routineType").toString()=="TABLE FUNCTION" ?
            "CREATE TABLE FUNCTION "+name+"(p_value INT64) AS (SELECT p_value AS result);" :
            "CREATE FUNCTION "+name+"(p_value INT64)\nRETURNS INT64 AS (p_value);";
        return "CREATE PROCEDURE "+name+"(IN p_value INT64)\nBEGIN\n    SELECT p_value AS result;\nEND;";
    }
    if(p.driver==K::Snowflake)return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value NUMBER)\nRETURNS NUMBER\nLANGUAGE SQL\nAS $$ p_value $$;":
        "CREATE PROCEDURE "+name+"(p_value NUMBER)\nRETURNS NUMBER\nLANGUAGE SQL\nEXECUTE AS CALLER\nAS $$\nBEGIN\n    RETURN p_value;\nEND;\n$$;";
    return n.kind=="function"?"CREATE FUNCTION "+name+"(p_value INTEGER)\nRETURNS result INTEGER\nLANGUAGE SQLSCRIPT\nSQL SECURITY INVOKER\nAS\nBEGIN\n    result := :p_value;\nEND;":
        "CREATE PROCEDURE "+name+"(IN p_value INTEGER)\nLANGUAGE SQLSCRIPT\nSQL SECURITY INVOKER\nAS\nBEGIN\n    SELECT :p_value AS result FROM DUMMY;\nEND;";
}
QString vendorRoutineDropSql(const ConnectionProfile& p,const CatalogNode& n) {
    if(informix(p.driver)){const auto specific=n.tableProperties.value("informixSpecificName").toString();if(!n.key.isEmpty() && !specific.isEmpty())return "DROP SPECIFIC "+n.kind.toUpper()+" "+q(specific,p.driver);const auto signature=n.tableProperties.value("informixSignature").toString();if(n.key.isEmpty() || signature.isEmpty())fail("删除例程需要精确 ID 和参数签名，请重新读取");return "DROP "+n.kind.toUpper()+" "+qualified(p,n)+checkedSignature(signature,p.driver);}
    if((p.driver==K::Snowflake || (p.driver==K::Oscar && n.kind=="function")) && !n.key.startsWith('('))fail("删除例程需要完整参数类型签名，请刷新目录");
    return "DROP "+QString(transwarp(p.driver)?"PLSQL ":"")+objectKeyword(n)+" "+qualified(p,n)+((p.driver==K::Snowflake || p.driver==K::Trino || (p.driver==K::Oscar && n.kind=="function"))?checkedSignature(n.key,p.driver):QString{});
}
QString vendorRoutineCompileSql(const ConnectionProfile& p,const CatalogNode& n) {
    if(p.driver==K::Oscar && n.tableProperties.value("routineOverloads").toInt()>1)fail("神通无法按参数签名单独编译重载；保存时由服务器编译，请核对服务器返回的诊断");
    if(p.driver==K::XuguDb)return "ALTER "+n.kind.toUpper()+" "+qualified(p,n)+" RECOMPILE";
    if(p.driver==K::SunDb || p.driver==K::Oscar)return "ALTER "+n.kind.toUpper()+" "+qualified(p,n)+" COMPILE";
    if(p.driver!=K::SapHana || n.kind!="procedure")fail("此例程没有独立编译操作");
    return "ALTER PROCEDURE "+qualified(p,n)+" RECOMPILE";
}
namespace {
QString trinoInlineRoutineSql(const SourceDefinition& definition, bool validate) {
    const auto& node=definition.node;
    if (!definition.exists || node.kind!="function" || node.key.isEmpty() || isSystemCatalogNode(K::Trino,node))
        fail("请选择已保存的 Trino 用户函数。");
    const Tokens tokens(definition.sql,K::Trino);
    const auto declaration=header(tokens,K::Trino);
    if (declaration.kind!="function" || declaration.body<0 ||
        (!tokens.word(declaration.body,"RETURN") && !tokens.word(declaration.body,"BEGIN")))
        fail("只可试跑具备完整 SQL 主体的 Trino 函数。");
    if (normalizedType(trinoSignature(declaration.types))!=normalizedType(node.key))
        fail("函数签名已变化。请保留原参数类型，或保存新的重载后试跑。");
    const QStringList scope{node.database,node.schema,node.object};
    for (qsizetype i=1;i<=declaration.parts.size();++i) {
        if (declaration.parts[declaration.parts.size()-i].compare(scope[scope.size()-i],Qt::CaseInsensitive)!=0)
            fail("试跑定义的函数名称与所选对象不同。");
    }
    singleDefinition(tokens,K::Trino,declaration);
    auto bytes=tokens.bytes;
    if (tokens.text(tokens.values.size()-1)==";") bytes.truncate(tokens.values.last().begin);
    else bytes.truncate(tokens.values.last().end); // A trailing line comment must not swallow the SELECT.
    for (int i=declaration.body-2;i>=0;--i) {
        if (tokens.values[i].begin<static_cast<std::size_t>(declaration.end)) break;
        if (tokens.word(i,"SECURITY") && (tokens.word(i+1,"INVOKER") || tokens.word(i+1,"DEFINER")))
            bytes.remove(tokens.values[i].begin,tokens.values[i+1].end-tokens.values[i].begin);
        if (tokens.word(i,"LANGUAGE") && !tokens.word(i+1,"SQL"))
            fail("仅 SQL 函数支持内联试跑。");
    }
    const QString testName="navidog_preview_function";
    if (!validate) {
        for (int i=0;i<tokens.values.size();++i) {
            const auto token=tokens.text(i);
            if (i>=declaration.body && QString(token).remove('"').compare(testName,Qt::CaseInsensitive)==0)
                fail("函数定义中已使用内联试跑名称。");
            if (tokens.values[i].kind==sql::TokenKind::Symbol && token=="?")
                fail("函数定义不可包含未绑定的占位符。");
        }
    }
    const auto local=q(validate ? declaration.parts.back() : testName,K::Trino);
    bytes.replace(0,declaration.end,("WITH FUNCTION "+local).toUtf8());
    QStringList arguments;
    for (const auto& type:declaration.types)
        arguments << (validate ? "CAST(NULL AS " : "CAST(? AS ")+type+")";
    const auto select="\nSELECT "+local+"("+arguments.join(", ")+")";
    return validate ? "EXPLAIN (TYPE VALIDATE) "+QString::fromUtf8(bytes)+select :
        QString::fromUtf8(bytes)+select+" AS RESULT";
}
}
QString trinoRoutineValidationSql(const SourceDefinition& definition) {
    return trinoInlineRoutineSql(definition,true);
}

QString trinoRoutineTrialSql(const SourceDefinition& definition) {
    return trinoInlineRoutineSql(definition,false);
}

void validateTrinoRoutine(Database& database,const ConnectionProfile& profile,const CatalogNode& node,
                          const Cancellation& cancel) {
    if (profile.driver!=K::Trino || profile.http.enabled || node.schema.isEmpty() ||
        node.schema.compare("system",Qt::CaseInsensitive)==0 || isSystemCatalogNode(profile.driver,node))
        fail("请选择可校验的 Trino 用户函数。");
    const auto scoped=scopeDatabase(profile,node);
    applyQuerySchema(database,scoped,node.schema,cancel);
    const auto definition=readVendorRoutine(database,scoped,node,cancel);
    const auto result=run(database,trinoRoutineValidationSql(definition),cancel,2);
    if (result.rows.size()!=1 || !result.rows.front().value(0).toBool())
        fail("Trino 未确认函数校验通过。");
}

QString rewriteVendorRoutine(const QString& sql,const ConnectionProfile& p,const CatalogNode& n) {
    const Tokens t(sql,p.driver);const auto h=header(t,p.driver);auto bytes=t.bytes;
    bytes.replace(h.begin,h.end-h.begin,qualified(p,n).toUtf8());return QString::fromUtf8(bytes);
}
QString vendorRoutineCallSql(const ConnectionProfile& p,const SourceDefinition& d) {
    QStringList args;
    if (p.driver==K::GBase8s && isPackageMember(d.node) &&
        d.node.tableProperties.value("gbase8sMemberUser").toString()!=d.node.schema)
        fail("请以包所属用户连接后生成调用 SQL。");
    if(informix(p.driver) && !isPackageMember(d.node) && d.creationContext["owner"].toString()!=d.creationContext["sessionUser"].toString())fail("请以例程所属用户连接后生成调用 SQL");
    if(informix(p.driver) && d.creationContext["informixArgumentCount"].toInt()>0 && d.parameters.isEmpty())fail("未读取到完整外部例程参数，请使用厂商调用接口");
    if(informix(p.driver) && !isPackageMember(d.node) && !d.creationContext["informixOracleSyntax"].toBool()){
        for(const auto& arg:d.parameters){if(arg.detail.startsWith("RETURN "))continue;if(!arg.detail.startsWith("IN "))fail("SPL 的 OUT / INOUT 参数须使用 JDBC 参数绑定或语句局部变量调用");args<<"CAST(NULL AS "+arg.detail.mid(3)+")";}
        return QString(d.node.kind=="function"?"EXECUTE FUNCTION ":"EXECUTE PROCEDURE ")+qualified(p,d.node)+"("+args.join(", ")+");";
    }
    if(domestic(p.driver)){
        const auto mode=p.driver==K::GBase8s && !gbase8sOracleMode(p) ?
            QString("SET ENVIRONMENT SQLMODE 'ORACLE';\n") : QString{};
        QStringList declarations;QString resultType;bool output=false;int index=0;
        for(const auto& arg:d.parameters){const auto split=arg.detail.indexOf(' ');const auto mode=arg.detail.left(split),type=arg.detail.mid(split+1);if(mode=="RETURN"){resultType=type;continue;}
            output|=mode=="OUT" || mode=="INOUT";const auto variable="v_p"+QString::number(++index);declarations<<"    "+variable+" "+type+" := NULL;";args<<variable;}
        if(output){if(d.node.kind=="function"){if(resultType.isEmpty())fail("未读取到完整返回类型");declarations<<"    v_result "+resultType+";";}
            return mode+"DECLARE\n"+declarations.join('\n')+"\nBEGIN\n    "+QString(d.node.kind=="function"?"v_result := ":"")+qualified(p,d.node)+"("+args.join(", ")+");\nEND;\n/";}
        args.clear();for(const auto& arg:d.parameters)if(!arg.detail.startsWith("RETURN "))args<<"CAST(NULL AS "+arg.detail.mid(arg.detail.indexOf(' ')+1)+")";
        if(d.node.kind=="function" && d.creationContext["tableFunction"].toBool())return mode+"SELECT * FROM TABLE("+qualified(p,d.node)+"("+args.join(", ")+"));";
        return mode+QString(d.node.kind=="function"?"SELECT ":"CALL ")+qualified(p,d.node)+"("+args.join(", ")+")"+(d.node.kind=="function" && !transwarp(p.driver)?" FROM dual":"")+";";
    }
    for(const auto& arg:d.parameters) {
        if(arg.detail.startsWith("RETURN "))continue;
        const auto type=arg.detail.mid(arg.detail.indexOf(' ')+1);
        args<<((p.driver==K::Snowflake || p.driver==K::Trino)?"CAST(NULL AS "+type+")":QString("NULL"))+" /* "+
            QString(arg.name+" "+arg.detail).replace("*/","* /").replace('\n',' ').replace('\r',' ')+" */";
    }
    if (p.driver==K::Snowflake && d.node.kind=="function" && d.creationContext["tableFunction"].toBool())
        return "SELECT * FROM TABLE("+qualified(p,d.node)+"("+args.join(", ")+"));";
    return (d.node.kind=="procedure"?QString("CALL "):d.creationContext["tableFunction"].toBool()?QString("SELECT * FROM "):QString("SELECT "))+
        qualified(p,d.node)+"("+args.join(", ")+")"+(p.driver==K::SapHana && d.node.kind=="function" && !d.creationContext["tableFunction"].toBool()?" FROM DUMMY":"")+";";
}
SourceDefinition readVendorRoutine(Database& db,const ConnectionProfile& p,const CatalogNode& n,const Cancellation& c) {
    if(p.driver==K::XuguDb)return readXuguRoutine(db,p,n,c);
    if(informix(p.driver))return readInformixRoutine(db,p,n,c);
    SourceDefinition d;d.node=n;d.exists=true;const bool procedure=n.kind=="procedure";QueryResult metadata;
    if(domestic(p.driver)){
        QJsonObject context;const auto definitions=domesticSources(db,p,n,c,false,&context);
        for(const auto& source:definitions){const Tokens t(source,p.driver);const auto h=header(t,p.driver);
            if(h.kind!=n.kind || h.parts.last().compare(n.object,transwarp(p.driver)?Qt::CaseInsensitive:Qt::CaseSensitive)!=0 || (transwarp(p.driver) && !n.key.isEmpty() && normalizedType(signatureKey(h.types))!=normalizedType(n.key)))continue;
            if(!d.sql.isEmpty())fail("此名称存在多个重载，请刷新目录并选择完整参数签名");d.sql=source;d.node.detail=h.types.join(", ");if(transwarp(p.driver) || p.driver==K::Oscar)d.node.key=signatureKey(h.types);if(p.driver==K::Oscar)context["oscarModes"]=h.modes.join(",");domesticParameters(d,p,h,t);}
        if(p.driver==K::Oscar)d.node.tableProperties["routineOverloads"]=context["routineOverloads"].toInt();d.creationContext=context;d.creationContext["language"]="PSM / PL/SQL";
    }else if(p.driver==K::Spanner) {
        // The database DDL includes complete SQL and remote function options;
        // ROUTINE_DEFINITION alone only supplies the body.
        for(const auto& text : readSpannerDatabaseDdl(db,c)) {
            if(!spannerFunctionDdl(text))continue;const Tokens t(text,p.driver);
            int i=1;if(t.word(i,"OR") && t.word(i+1,"REPLACE"))i+=2;
            if(!t.word(0,"CREATE") || !t.word(i,"FUNCTION"))continue;
            const auto h=header(t,p.driver);
            if(h.parts.size()!=2 || h.parts[0]!=n.schema || h.parts[1]!=n.object)continue;
            if(!d.sql.isEmpty())fail("函数目录未能唯一定位");d.sql=text;
            for(int arg=0;arg<h.names.size();++arg)addParameter(d,h.names[arg],h.modes.value(arg,"IN"),h.types[arg]);
            d.creationContext={{"language","GoogleSQL"}};
        }
        if(d.sql.isEmpty())fail("数据库 DDL 未包含此函数的完整定义，请确认函数仍存在及当前账号具有 DDL 查看权限");
    } else if(p.driver==K::Trino) {
        checkedSignature(n.key,p.driver);
        const auto rows=run(db,"SHOW CREATE FUNCTION "+qualified(p,n),c);
        for(const auto& row:rows.rows) {
            const auto text=row[0].toString();const Tokens t(text,p.driver);const auto h=header(t,p.driver);
            if(normalizedType(trinoSignature(h.types))!=normalizedType(n.key))continue;
            if(!d.sql.isEmpty())fail("函数签名未能唯一定位");d.sql=text;
            for(int i=0;i<h.names.size();++i)addParameter(d,h.names[i],"IN",h.types[i]);
        }
        if(d.sql.isEmpty())fail("函数不存在或参数签名已变化");
        d.creationContext={{"language","服务器定义"},{"signature",n.key}};
    } else if(p.driver==K::Snowflake) {
        checkedSignature(n.key,p.driver);
        const auto rows=run(db,"SELECT GET_DDL("+lit(n.kind.toUpper())+","+snowflakeLiteral(qualified(p,n)+n.key)+",TRUE)",c,2);
        if(rows.rows.size()!=1)fail("未能完整读取例程定义");
        d.sql=rows.rows[0][0].toString();
        d.creationContext={{"language","服务器定义"},{"signature",n.key}};
        const Tokens t(d.sql,p.driver);const auto h=header(t,p.driver);
        if(normalizedType(snowflakeSignature(h.types))!=normalizedType(n.key))fail("服务器返回了不同参数签名的例程定义");
        for (int i=0;i+1<h.body;++i)
            if (t.word(i,"RETURNS") && t.word(i+1,"TABLE")) d.creationContext["tableFunction"]=true;
        for(int i=0;i<h.names.size();++i)addParameter(d,h.names[i],h.modes.value(i,"IN"),h.types.value(i));
    } else if(p.driver==K::SapHana) {
        const QString object=procedure?"PROCEDURE":"FUNCTION";
        const auto rows=run(db,"SELECT DEFINITION,"+object+"_OID,IS_VALID,SQL_SECURITY,DEFAULT_SCHEMA_NAME"+
            (procedure?QString{}:",FUNCTION_USAGE_TYPE")+" FROM SYS."+object+
            "S WHERE SCHEMA_NAME="+lit(n.schema)+" AND "+object+"_NAME="+lit(n.object)+
            (n.key.isEmpty()?QString{}:" AND "+object+"_OID="+lit(n.key)),c,2);
        if(rows.rows.size()!=1)fail("例程不存在或 OID 已变化");
        const auto& row=rows.rows[0];d.sql=row[0].toString();d.node.key=row[1].toString();
        d.creationContext={{"language","SQLSCRIPT"},{"status",row[2].toString()},{"security",row[3].toString()},{"defaultSchema",row[4].toString()},
            {"tableFunction",!procedure && row.value(5).toString()=="TABLE"}};
        const auto args=run(db,"SELECT PARAMETER_NAME,PARAMETER_TYPE,DATA_TYPE_NAME,LENGTH,SCALE FROM SYS."+object+
            "_PARAMETERS WHERE SCHEMA_NAME="+lit(n.schema)+" AND "+object+"_NAME="+lit(n.object)+" ORDER BY POSITION",c);
        for(const auto& arg:args.rows) {
            auto type=arg[2].toString();
            if(type=="VARCHAR" || type=="NVARCHAR" || type=="CHAR" || type=="NCHAR" || type=="VARBINARY")type+="("+arg[3].toString()+")";
            if(type=="DECIMAL")type+="("+arg[3].toString()+","+arg[4].toString()+")";
            addParameter(d,arg[0].toString(),arg[1].toString(),type);
        }
    } else {
        db.setQuerySchema(n.schema,c);
        const auto rows=run(db,"SELECT ddl,routine_type,routine_body,external_language,is_deterministic,created,last_altered FROM "+
            bigInfo(p,n,"ROUTINES")+" WHERE routine_name="+bigQueryString(n.object)+" AND "+
            (procedure?"routine_type='PROCEDURE'":"routine_type!='PROCEDURE'"),c,2);
        if(rows.rows.size()!=1)fail("例程不存在或身份不唯一");
        const auto& row=rows.rows[0];d.sql=row[0].toString();d.node.tableProperties["routineType"]=row[1].toString();
        d.creationContext={{"language",row[3].toString().isEmpty()?row[2].toString():row[3].toString()},
            {"deterministic",row[4].toString()},{"created",row[5].toString()},{"altered",row[6].toString()},
            {"tableFunction",row[1].toString()=="TABLE FUNCTION"}};
        const auto args=run(db,"SELECT parameter_name,parameter_mode,data_type,is_result FROM "+bigInfo(p,n,"PARAMETERS")+
            " WHERE specific_name="+bigQueryString(n.object)+" ORDER BY ordinal_position",c);
        for(const auto& arg:args.rows)addParameter(d,arg[0].toString(),arg[3].toString()=="YES"?"RETURN":arg[1].toString(),arg[2].toString());
    }
    if(d.sql.trimmed().isEmpty())fail("无权读取完整例程定义，或定义已加密");
    const Tokens t(d.sql,p.driver);const auto h=header(t,p.driver);
    if(h.kind!=n.kind || h.parts.last().compare(n.object,p.driver==K::Trino || transwarp(p.driver)?Qt::CaseInsensitive:Qt::CaseSensitive)!=0)fail("服务器返回的定义与当前例程不一致");
    if(p.driver==K::Trino)d.node.name=d.node.object=h.parts.last();
    return d;
}
QString vendorRoutineChangeSql(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& n,const QString& input,bool remove) {
    if(p.readOnly || p.http.enabled)fail("例程修改需要可写的直连或 SSH 连接");
    if(remove){if(!before.exists)fail("例程尚未创建");return vendorRoutineDropSql(p,before.node);}
    if(input.contains(QChar(0)) || input.toUtf8().size()>4*1024*1024)fail("例程定义无效或超过 4 MB");
    auto source=input.trimmed();if(domestic(p.driver) && source.endsWith("\n/"))source.chop(2);
    const Tokens t(source,p.driver);const auto h=header(t,p.driver);
    if(p.driver==K::Trino && database(p,n).compare("system",Qt::CaseInsensitive)==0 && n.schema.compare("builtin",Qt::CaseInsensitive)==0)fail("内置函数不支持创建或替换");
    bool returning=false;for(int i=0;i<t.values.size();++i)returning|=t.word(i,"RETURNING");const bool legacyInformix=informix(p.driver) && n.kind=="function" && h.kind=="procedure" && returning;
    if((h.kind!=n.kind && !legacyInformix) || h.parts.isEmpty() || h.parts.last()!=n.object ||
       (h.parts.size()>1 && h.parts[h.parts.size()-2]!=n.schema) ||
       (h.parts.size()>2 && h.parts[0]!=database(p,n)))fail("定义中的名称、Schema 或数据库与当前例程不一致");
    if(p.driver==K::XuguDb && before.exists && (normalizedType(signatureKey(h.types))!=normalizedType(before.creationContext["xuguSignature"].toString()) || h.modes.join(',')!=before.creationContext["xuguModes"].toString()))fail("已有虚谷例程的参数类型和模式不能改变，请新建例程后迁移调用");
    if(informix(p.driver) && before.exists && !remove && (normalizedType(signatureKey(h.types))!=normalizedType(before.creationContext["informixSignature"].toString()) || h.modes.join(',')!=before.creationContext["informixModes"].toString()))fail("已有例程的参数类型和模式不能改变，请新建重载");
    if((transwarp(p.driver) || p.driver==K::Oscar) && before.exists && (p.driver==K::Oscar?oscarSignature(h.types)!=oscarSignature(before.node.key):normalizedType(signatureKey(h.types))!=normalizedType(before.node.key)))fail("已有例程参数签名不能改变，请新建重载");
    if(p.driver==K::Oscar && before.exists && before.creationContext["oscarModes"].toString()!=h.modes.join(","))fail("已有例程参数模式不能改变，请新建例程后迁移调用");
    if(p.driver==K::Trino && before.exists && normalizedType(trinoSignature(h.types))!=normalizedType(before.node.key))fail("已有函数参数签名不能改变，请新建重载");
    if(p.driver==K::Snowflake && before.exists && normalizedType(snowflakeSignature(h.types))!=normalizedType(before.node.key))
        fail("已有例程的参数签名不能改变；请新建重载");
    singleDefinition(t,p.driver,h);
    auto bytes=t.bytes;
    if(p.driver==K::Trino && !t.values.isEmpty() && t.text(t.values.size()-1)==";")bytes.remove(t.values.last().begin,t.values.last().end-t.values.last().begin);
    // Snowflake otherwise discards existing EXECUTE grants when replacing a routine.
    if(p.driver==K::Snowflake && before.exists) {
        bool copy=false;for(int i=0;i<t.values.size()-1;++i)if(t.word(i,"COPY") && t.word(i+1,"GRANTS"))copy=true;
        if(!copy){if(h.body<0)fail("定义中未找到例程主体");bytes.insert(t.values[h.body].begin,"COPY GRANTS\n");}
    }
    bytes.replace(h.begin,h.end-h.begin,qualified(p,n).toUtf8());
    bytes.replace(h.operationBegin,h.operationEnd-h.operationBegin,before.exists?
        (p.driver==K::SapHana?"ALTER":"CREATE OR REPLACE"):"CREATE");
    return QString::fromUtf8(bytes).trimmed();
}
SourceDesignResult applyVendorRoutine(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& requested,
                                     const QString& input,bool remove,const Cancellation& c) {
    if(informix(p.driver))return applyInformixRoutine(
        informixObjectProfile(p,requested,InformixSqlMode::Configured),before,requested,input,remove,c);
    SourceDesignResult out;out.definition=before;std::unique_ptr<Database> db;bool attempted=false;
    try {
        const auto sql=vendorRoutineChangeSql(p,before,requested,input,remove);
        auto connection=p;
        if (p.driver==K::Trino) {
            if (requested.schema.isEmpty() || requested.schema.compare("system",Qt::CaseInsensitive)==0 ||
                isSystemCatalogNode(p.driver,requested)) fail("系统函数仅供查看。");
            connection=scopeDatabase(p,requested);
            connection.advanced.initialSql.clear();
        }
        db=connectDatabase(connection);
        if (p.driver==K::Trino) applyQuerySchema(*db,connection,requested.schema,c);
        if(p.driver==K::BigQuery) db->setQuerySchema(requested.schema,c);
        if(transwarp(p.driver)){run(*db,"USE "+q(domesticScope(p,requested),K::MariaDB),c);run(*db,"SET plsql.use.slash=true",c);}
        if(remove && (transwarp(p.driver) || (p.driver==K::Oscar && requested.kind=="procedure"))){auto group=requested;group.key.clear();if(domesticSources(*db,p,group,c,false).size()!=1)fail("此数据库按名称删除整组重载；请在 SQL 中明确处理所有签名，当前重载未删除");}
        if(before.exists) {
            const auto fresh=readVendorRoutine(*db,p,before.node,c);
            if(fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)fail("例程已被其他会话修改，请重新读取后核对");
        }
        attempted=true;run(*db,sql,c);out.applied=true;out.deleted=remove;out.definition.node=requested;out.definition.exists=!remove;
        if(p.driver==K::Oscar && !remove){try{run(*db,vendorRoutineCompileSql(p,requested),c);}catch(const std::exception& e){out.warning="定义已保存；独立编译未能确认结果："+QString::fromUtf8(e.what());}}
        if(!remove) {
            auto n=requested;if(p.driver==K::XuguDb)n.key.clear();
            if(transwarp(p.driver) || p.driver==K::Oscar){const Tokens t(input,p.driver);n.key=signatureKey(header(t,p.driver).types);}
            if(p.driver==K::Snowflake || p.driver==K::Trino){const Tokens t(input,p.driver);const auto h=header(t,p.driver);n.key=p.driver==K::Snowflake?snowflakeSignature(h.types):trinoSignature(h.types);n.detail=h.types.join(", ");}
            try{out.definition=readVendorRoutine(*db,p,n,c);if(p.driver==K::XuguDb && !out.definition.creationContext["status"].toString().startsWith('T',Qt::CaseInsensitive))out.warning="服务器已保存定义，但例程编译无效，请检查源码和依赖对象。";}
            catch(const std::exception& e){out.refreshError=QString::fromUtf8(e.what());out.definition.node=n;out.definition.sql=sql;}
        }
    }catch(const std::exception& e){out.error=QString::fromUtf8(e.what());out.cancelled=c->load();out.partial=attempted && (out.cancelled || (db && !db->healthy()));
        if(p.driver==K::XuguDb && attempted && !remove && db && db->healthy()){
            try{auto n=requested;n.key.clear();const auto actual=readXuguRoutine(*db,p,n,cancellation());
                if(!before.exists){out.definition=actual;out.partial=true;out.warning="服务器已保存此定义，请重新读取并检查编译状态。";}
                else if(actual.sql!=before.sql || actual.creationContext!=before.creationContext){
                    run(*db,vendorRoutineChangeSql(p,before,before.node,before.sql,false),cancellation());out.definition=readXuguRoutine(*db,p,n,cancellation());out.restored=out.definition.sql==before.sql;
                    if(!out.restored)out.partial=true;
                }
            }catch(const std::exception& recovery){if(before.exists){out.partial=true;out.warning="无法确认原例程是否完整保留："+QString::fromUtf8(recovery.what());}}
        }
    }
    return out;
}
} // namespace navidog
