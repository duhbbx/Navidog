#include "quesail/spanner.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult executeCatalog(Database& database,const QString& sql,const QVector<QVariant>& args,
                           const Cancellation& cancel) {
    const auto rows=database.executeBound(sql,args,{4096,8*1024*1024,65536},cancel);
    if (rows.cancelled || cancel->load()) fail("Spanner 目录读取已停止。");
    if (!rows.error.isEmpty()) fail(rows.error);
    if (rows.truncated || rows.cellTruncated) fail("Spanner 目录超过完整读取上限。");
    return rows;
}
QString identifier(QString name,K kind=K::Spanner) {
    static const QRegularExpression valid(R"(\A[A-Za-z][A-Za-z0-9_]{0,127}\z)");
    if (kind==K::SpannerPostgres) {
        static const QRegularExpression postgres(R"(\A[A-Za-z_][A-Za-z0-9_]{0,62}\z)");
        if (!postgres.match(name).hasMatch()) fail("Spanner PostgreSQL 对象名称无效。");
    } else if (!valid.match(name).hasMatch()) fail("Spanner 对象名称无效。");
    return quoteIdentifier(std::move(name),kind);
}
QString typeName(const QString& input,K kind) {
    const auto type=input.simplified().toUpper();
    if (kind==K::SpannerPostgres) {
        static const QRegularExpression postgres(
            R"(\A(?:BOOL|BOOLEAN|BIGINT|INT8|FLOAT4|FLOAT8|REAL|DOUBLE PRECISION|NUMERIC|DECIMAL|DATE|TIMESTAMPTZ|TIMESTAMP WITH TIME ZONE|SPANNER\.COMMIT_TIMESTAMP|UUID|JSONB|BYTEA|INTERVAL|TEXT|TOKENLIST|(?:VARCHAR|CHARACTER VARYING)(?:\([1-9][0-9]{0,6}\))?)(?:\[\])?\z)");
        if (postgres.match(type).hasMatch()) return type.toLower();
        fail("请选择受支持的 Spanner PostgreSQL 字段类型。");
    }
    static const QRegularExpression scalar(
        R"(\A(?:BOOL|INT64|FLOAT32|FLOAT64|NUMERIC|DATE|TIMESTAMP|UUID|JSON|TOKENLIST|(?:STRING|BYTES)\((?:MAX|[1-9][0-9]{0,8})\))\z)");
    if (scalar.match(type).hasMatch()) return type;
    if (type.startsWith("ARRAY<") && type.endsWith('>') && !type.mid(6).startsWith("ARRAY<"))
        return "ARRAY<"+typeName(type.mid(6,type.size()-7),kind)+">";
    fail("请选择受支持的 Spanner 字段类型。复杂 Proto 类型可在 GoogleSQL 编辑器中管理。");
}
QString expression(const QString& input,K kind) {
    const auto bytes=input.trimmed().toUtf8();
    const auto parsed=sql::lex(bytes.toStdString(),scriptDialect(kind));
    if (bytes.contains('\0') || bytes.size()>16384 || parsed.tokens.empty() || !parsed.diagnostics.empty())
        fail("Spanner 表表达式无效。");
    int depth=0;
    for (const auto& token : parsed.tokens) {
        const auto word=bytes.mid(token.begin,token.end-token.begin);
        if (word=="(" || word=="[") ++depth;
        if (word==")" || word=="]") --depth;
        if (depth<0 || word==";" || word=="?" || word=="@" || (word=="," && !depth) || token.kind==sql::TokenKind::Comment)
            fail("请输入单一的 Spanner 表表达式。");
    }
    if (depth) fail("Spanner 表表达式缺少括号。");
    return QString::fromUtf8(bytes);
}
QString columnType(const TableColumn& col,K kind) {
    return typeName(col.type,kind)+(col.nullable ? "" : " NOT NULL");
}
QString declaration(const TableColumn& col,K kind) {
    auto sql=identifier(col.name,kind)+" "+columnType(col,kind);
    if (col.autoIncrement || !col.protectedReason.isEmpty() || !col.attributes.isEmpty() ||
        !col.comment.isEmpty() || !col.collation.isEmpty())
        fail("请使用原生 SQL 创建标识或带存储选项的字段。");
    if (!col.generatedExpression.isEmpty()) {
        const auto formula=expression(col.generatedExpression,kind);
        if (kind==K::SpannerPostgres)
            sql += " GENERATED ALWAYS AS ("+formula+")"+(col.generation=="VIRTUAL" ? " VIRTUAL" : " STORED");
        else sql += " AS ("+formula+")"+(col.generation=="STORED" ? " STORED" : "");
    } else if (!col.defaultExpression.isEmpty())
        sql+=" DEFAULT ("+expression(col.defaultExpression,kind)+")";
    return sql;
}
QString columns(const QStringList& source,K kind=K::Spanner) {
    QStringList result;
    for (const auto& column : source) result<<identifier(column,kind);
    if (result.isEmpty()) fail("请选择 Spanner 字段。");
    return result.join(", ");
}
QStringList primary(const TableDefinition& table) {
    QVector<QPair<int,QString>> ordered;
    for (const auto& col : table.columns) if (col.primaryKey>0) ordered<<qMakePair(col.primaryKey,col.name);
    std::sort(ordered.begin(),ordered.end());
    QStringList result;
    for (const auto& entry : ordered) result<<entry.second;
    return result;
}
QString constraint(const ConnectionProfile& profile,const CatalogNode& table,const TableObject& item) {
    const auto prefix="CONSTRAINT "+identifier(item.name,profile.driver)+" ";
    if (item.kind==TableObjectKind::Check) return prefix+"CHECK ("+expression(item.expression,profile.driver)+")";
    if (item.kind!=TableObjectKind::ForeignKey || item.columns.size()!=item.referenceColumns.size() ||
        item.deferrable || item.initiallyDeferred || item.onUpdate!="NO ACTION" ||
        (profile.driver==K::SpannerPostgres && !item.enabled) ||
        !QStringList{"NO ACTION","CASCADE","SET NULL"}.contains(item.onDelete))
        fail("请选择支持的 Spanner 外键规则和成对字段。");
    auto reference=table;
    reference.schema=item.referenceSchema;
    reference.object=item.referenceTable;
    if (!item.referenceDatabase.isEmpty() && item.referenceDatabase!=profile.database) fail("Spanner 外键必须在同一数据库内。");
    return prefix+"FOREIGN KEY ("+columns(item.columns,profile.driver)+") REFERENCES "+
        spannerObjectName(profile,reference)+" ("+columns(item.referenceColumns,profile.driver)+")"+
        (item.onDelete=="NO ACTION"?QString{}:" ON DELETE "+item.onDelete)+(item.enabled?"":" NOT ENFORCED");
}
QString indexDdl(const ConnectionProfile& profile,const CatalogNode& table,const TableObject& item) {
    if (item.kind!=TableObjectKind::Index || !item.sql.isEmpty() || !item.predicate.isEmpty() || !item.comment.isEmpty() ||
        !QStringList{"","BTREE","NULL_FILTERED"}.contains(item.method))
        fail("此入口支持普通及 NULL_FILTERED Spanner 二级索引。");
    auto index=table;
    index.object=item.name;
    const auto keys=parseIdentifierList(item.expression,profile.driver);
    const bool postgres=profile.driver==K::SpannerPostgres;
    auto ddl="CREATE "+QString(item.unique ? "UNIQUE " : "")+
        (!postgres && item.method=="NULL_FILTERED" ? "NULL_FILTERED " : "")+
        "INDEX "+(postgres ? identifier(index.object,profile.driver) : spannerObjectName(profile,index))+
        " ON "+spannerObjectName(profile,table)+" ("+columns(keys,profile.driver)+")";
    if (!item.referenceColumns.isEmpty())
        ddl+=(postgres ? " INCLUDE (" : " STORING (")+columns(item.referenceColumns,profile.driver)+")";
    if (postgres && item.method=="NULL_FILTERED") {
        QStringList predicates;
        for (const auto& key : keys) predicates << identifier(key,profile.driver)+" IS NOT NULL";
        ddl += " WHERE "+predicates.join(" AND ");
    }
    return ddl;
}
struct DdlName {
    QStringList parts;
    qsizetype begin=0,end=0;
    int next=0;
};
using Tokens=QVector<sql::Token>;
QString tokenText(const QByteArray& bytes,const Tokens& tokens,int index) {
    if (index<0 || index>=tokens.size()) return {};
    const auto& token=tokens[index];
    return QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin));
}
Tokens ddlTokens(const QByteArray& bytes,K kind) {
    const auto parsed=sql::lex(bytes.toStdString(),scriptDialect(kind));
    Tokens tokens;
    if (parsed.diagnostics.empty())
        for (const auto& token : parsed.tokens)
            if (token.kind!=sql::TokenKind::Comment) tokens<<token;
    return tokens;
}
DdlName nameAt(const QByteArray& bytes,const Tokens& tokens,int at) {
    if (at<0 || at>=tokens.size()) return {};
    DdlName result;
    result.begin=tokens[at].begin;
    for (;;) {
        auto value=tokenText(bytes,tokens,at);
        if (tokens[at].kind==sql::TokenKind::Identifier) value=value.mid(1,value.size()-2);
        else if (tokens[at].kind!=sql::TokenKind::Word) return {};
        const auto parts=value.split('.');
        if (parts.contains(QString{})) return {};
        result.parts<<parts;
        result.end=tokens[at].end;
        if (tokenText(bytes,tokens,at+1)!=".") break;
        at+=2;
        if (at>=tokens.size()) return {};
    }
    result.next=at+1;
    return result;
}
DdlName createName(const QByteArray& bytes,const Tokens& tokens,const QString& kind) {
    const auto word=[&](int index) { return tokenText(bytes,tokens,index).toUpper(); };
    if (word(0)!="CREATE") return {};
    int at=1;
    if (word(at)=="OR" && word(at+1)=="REPLACE") at+=2;
    if (kind=="INDEX")
        while (QStringList{"UNIQUE","NULL_FILTERED","SEARCH","VECTOR"}.contains(word(at))) ++at;
    if (kind=="CHANGE STREAM") {
        if (word(at)!="CHANGE" || word(at+1)!="STREAM") return {};
        at+=2;
    } else if (word(at++)!=kind.toUpper()) return {};
    if (word(at)=="IF" && word(at+1)=="NOT" && word(at+2)=="EXISTS") at+=3;
    return nameAt(bytes,tokens,at);
}
QStringList ddlIdentity(const QString& statement,const QString& kind,K driver) {
    const auto bytes=statement.toUtf8();
    return createName(bytes,ddlTokens(bytes,driver),kind).parts;
}
QStringList identity(const CatalogNode& node) {
    return node.schema.isEmpty() ? QStringList{node.object} : QStringList{node.schema,node.object};
}
QString copyObjectName(const CatalogNode& destination,const QString& object,const QByteArray& kind,K driver) {
    const auto key=(identity(destination).join('.')+"."+object).toUtf8()+kind;
    const auto hash=QCryptographicHash::hash(key,QCryptographicHash::Sha256).toHex().left(12);
    return destination.object.left(driver==K::SpannerPostgres ? 63-int(kind.size())-14 : 100)+"_"+QString::fromLatin1(kind)+"_"+QString::fromLatin1(hash);
}
}

QString spannerObjectName(const ConnectionProfile& profile,const CatalogNode& node) {
    if (!node.database.isEmpty() && node.database!=profile.database)
        fail("请在当前 Spanner 数据库范围内操作。");
    return node.schema.isEmpty() ? identifier(node.object,profile.driver) :
        identifier(node.schema,profile.driver)+"."+identifier(node.object,profile.driver);
}

QStringList readSpannerDatabaseDdl(Database& database,const Cancellation& cancel) {
    const auto result=database.jdbcMetadata(JdbcMetadata::SpannerDatabaseDdl,{},{},
                                             {10000,24*1024*1024,1048576},cancel);
    if (!result.error.isEmpty()) fail(result.error);
    if (result.cancelled || cancel->load()) fail("Spanner 结构读取已停止。");
    if (result.truncated || result.cellTruncated) fail("Spanner 数据库定义超出完整读取上限。");
    QStringList statements;
    for (const auto& row : result.rows) if (!row.value(0).toString().isEmpty()) statements<<row[0].toString();
    return statements;
}

QString readSpannerObjectDdl(Database& database,const ConnectionProfile& profile,const CatalogNode& node,
                             const Cancellation& cancel) {
    spannerObjectName(profile,node);
    const auto target=node.schema.isEmpty() ? QStringList{node.object} : QStringList{node.schema,node.object};
    QString found;
    for (const auto& ddl : readSpannerDatabaseDdl(database,cancel)) {
        auto candidate=ddlIdentity(ddl,node.kind,profile.driver);
        if (profile.driver==K::SpannerPostgres && candidate.size()==1 && node.schema=="public")
            candidate.prepend("public");
        if (candidate!=target) continue;
        if (!found.isEmpty()) fail("Spanner 目录未能唯一确认对象定义。");
        found=ddl;
    }
    if (found.isEmpty()) fail("Spanner 数据库目录未返回所选对象定义。");
    return found;
}

bool spannerPostgresScalarColumn(const TableColumn& col) {
    const auto type=col.type.simplified().toUpper().section('(',0,0);
    return !col.type.contains('[') && QStringList{"BOOL","BOOLEAN","BIGINT","INT8","FLOAT4","FLOAT8","REAL",
        "DOUBLE PRECISION","NUMERIC","DECIMAL","DATE","TIMESTAMPTZ","TIMESTAMP WITH TIME ZONE","UUID",
        "TEXT","VARCHAR","CHARACTER VARYING","BYTEA"}.contains(type);
}
bool spannerScalarColumn(const TableColumn& col) {
    return QStringList{"BOOL","INT64","FLOAT32","FLOAT64","NUMERIC","DATE","TIMESTAMP","BYTES","STRING"}
        .contains(col.type.section('(',0,0).toUpper());
}

TableDefinition readSpannerTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                 const Cancellation& cancel,bool details) {
    spannerObjectName(profile,node);
    const bool postgres=profile.driver==K::SpannerPostgres;
    const QVector<QVariant> bound{postgres && node.schema.isEmpty() ? QString("public") : node.schema,node.object};
    const auto entry=executeCatalog(db,"SELECT TABLE_TYPE,SPANNER_STATE FROM INFORMATION_SCHEMA.TABLES "
                                      "WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",bound,cancel);
    const auto expected=node.kind=="view" ? "VIEW" : "BASE TABLE";
    if (entry.rows.size()!=1 || entry.rows.front().value(0).toString()!=expected)
        fail("Spanner 表或视图已不存在或类型发生变化。");
    TableDefinition table;
    table.node=node;
    table.node.detail=expected;
    table.node.database=profile.database;
    table.exists=true;
    table.detailsLoaded=details;
    QHash<QString,int> primaryOrder;
    if (node.kind=="table") {
        const auto keys=executeCatalog(db,"SELECT COLUMN_NAME,ORDINAL_POSITION FROM INFORMATION_SCHEMA.INDEX_COLUMNS "
                                          "WHERE TABLE_SCHEMA=? AND TABLE_NAME=? AND INDEX_NAME='PRIMARY_KEY' ORDER BY ORDINAL_POSITION",
                                          bound,cancel);
        for (const auto& key : keys.rows) primaryOrder.insert(key.value(0).toString(),key.value(1).toInt());
        if (!primaryOrder.isEmpty()) table.primaryKeyName="PRIMARY_KEY";
    }
    const auto fields=executeCatalog(db,QString("SELECT COLUMN_NAME,SPANNER_TYPE,IS_NULLABLE,COLUMN_DEFAULT,"
        "GENERATION_EXPRESSION,IS_STORED,IS_IDENTITY,")+(postgres ? "'FALSE'" : "IS_HIDDEN")+
        ",ON_UPDATE_EXPRESSION,SPANNER_STATE "
        "FROM INFORMATION_SCHEMA.COLUMNS "
        "WHERE TABLE_SCHEMA=? AND TABLE_NAME=? ORDER BY ORDINAL_POSITION",bound,cancel);
    for (const auto& row : fields.rows) {
        TableColumn col;
        col.name=col.originalName=row.value(0).toString();
        col.type=row.value(1).toString();
        col.nullable=row.value(2).toString()=="YES";
        col.defaultExpression=row.value(3).toString();
        col.generatedExpression=row.value(4).toString();
        if (row.value(5).toString()=="YES") col.generation="STORED";
        else if (postgres && !col.generatedExpression.isEmpty()) col.generation="VIRTUAL";
        col.autoIncrement=row.value(6).toString()=="YES";
        if (!col.generatedExpression.isEmpty()) col.protectedReason="Spanner 生成字段由服务端计算。";
        if (row.value(7).toString()=="TRUE") col.protectedReason="Spanner 隐藏字段按目录定义保留。";
        if (!row.value(8).toString().isEmpty()) col.protectedReason="Spanner ON UPDATE 字段按目录定义保留。";
        if (row.value(9).toString()=="WRITE_ONLY" || row.value(9).toString()=="NO_WRITE") fail("Spanner 正在回填字段，请在回填完成后刷新。");
        col.primaryKey=primaryOrder.value(col.name);
        if (col.name.isEmpty() || col.type.isEmpty()) fail("Spanner 字段目录不完整。");
        table.columns<<col;
    }
    if (table.columns.isEmpty()) fail("Spanner 未返回可读表字段。");
    if (!details) return table;
    table.rawSql=readSpannerObjectDdl(db,profile,node,cancel);
    if (node.kind!="table") return table;
    const auto indexes=executeCatalog(db,
        "SELECT i.INDEX_NAME,i.INDEX_TYPE,i.IS_UNIQUE,i.IS_NULL_FILTERED,i.SPANNER_IS_MANAGED,"
        " c.COLUMN_NAME,c.ORDINAL_POSITION,c.COLUMN_ORDERING,i.PARENT_TABLE_NAME FROM INFORMATION_SCHEMA.INDEXES i "
        "JOIN INFORMATION_SCHEMA.INDEX_COLUMNS c ON c.TABLE_SCHEMA=i.TABLE_SCHEMA AND c.TABLE_NAME=i.TABLE_NAME "
        "AND c.INDEX_NAME=i.INDEX_NAME WHERE i.TABLE_SCHEMA=? AND i.TABLE_NAME=? AND i.INDEX_NAME<>'PRIMARY_KEY' "
        "ORDER BY i.INDEX_NAME,c.ORDINAL_POSITION,c.COLUMN_NAME",bound,cancel);
    for (const auto& row : indexes.rows) {
        const auto name=row.value(0).toString();
        if (table.objects.isEmpty() || table.objects.back().name!=name) {
            TableObject index;
            index.kind=TableObjectKind::Index;
            index.name=index.originalName=name;
            const auto flag=[&](int index) { return postgres ? row.value(index).toString()=="YES" : row.value(index).toBool(); };
            index.unique=flag(2);
            index.constraint=flag(4);
            index.method=flag(3) ? "NULL_FILTERED" : "BTREE";
            const auto indexType=row.value(1).toString();
            if (index.constraint || (postgres ? indexType!="GLOBAL" : indexType!="INDEX") || !row.value(8).toString().isEmpty())
                index.protectedReason="Spanner 托管或专用索引保留原定义。";
            table.objects<<index;
        }
        auto& index=table.objects.back();
        const auto nameValue=row.value(5).toString();
        if (row.value(6).isNull()) index.referenceColumns<<nameValue;
        else {
            index.columns<<nameValue;
            index.expression=columns(index.columns,profile.driver);
            if (row.value(7).toString()=="DESC") index.protectedReason="含降序键的索引请在原生 SQL 中保留排序定义。";
        }
    }
    const auto checks=executeCatalog(db,
        "SELECT t.CONSTRAINT_NAME,c.CHECK_CLAUSE FROM INFORMATION_SCHEMA.TABLE_CONSTRAINTS t "
        "JOIN INFORMATION_SCHEMA.CHECK_CONSTRAINTS c ON c.CONSTRAINT_SCHEMA=t.CONSTRAINT_SCHEMA "
        "AND c.CONSTRAINT_NAME=t.CONSTRAINT_NAME WHERE t.TABLE_SCHEMA=? AND t.TABLE_NAME=? AND t.CONSTRAINT_TYPE='CHECK'",
        bound,cancel);
    for (const auto& row : checks.rows) {
        TableObject check;
        check.kind=TableObjectKind::Check;
        check.name=check.originalName=row.value(0).toString();
        check.expression=row.value(1).toString();
        table.objects<<check;
    }
    const auto foreign=executeCatalog(db,
        "SELECT r.CONSTRAINT_NAME,k.COLUMN_NAME,p.TABLE_SCHEMA,p.TABLE_NAME,p.COLUMN_NAME,r.DELETE_RULE,t.ENFORCED "
        "FROM INFORMATION_SCHEMA.REFERENTIAL_CONSTRAINTS r "
        "JOIN INFORMATION_SCHEMA.KEY_COLUMN_USAGE k ON k.CONSTRAINT_SCHEMA=r.CONSTRAINT_SCHEMA AND k.CONSTRAINT_NAME=r.CONSTRAINT_NAME "
        "JOIN INFORMATION_SCHEMA.TABLE_CONSTRAINTS t ON t.CONSTRAINT_SCHEMA=r.CONSTRAINT_SCHEMA "
        "AND t.CONSTRAINT_NAME=r.CONSTRAINT_NAME AND t.TABLE_SCHEMA=k.TABLE_SCHEMA AND t.TABLE_NAME=k.TABLE_NAME "
        "JOIN INFORMATION_SCHEMA.KEY_COLUMN_USAGE p ON p.CONSTRAINT_SCHEMA=r.UNIQUE_CONSTRAINT_SCHEMA "
        "AND p.CONSTRAINT_NAME=r.UNIQUE_CONSTRAINT_NAME AND p.ORDINAL_POSITION=k.POSITION_IN_UNIQUE_CONSTRAINT "
        "WHERE k.TABLE_SCHEMA=? AND k.TABLE_NAME=? ORDER BY 1,k.ORDINAL_POSITION",bound,cancel);
    for (const auto& row : foreign.rows) {
        const auto name=row.value(0).toString();
        if (table.objects.isEmpty() || table.objects.back().name!=name) {
            TableObject key;
            key.kind=TableObjectKind::ForeignKey;
            key.name=key.originalName=name;
            key.referenceSchema=row.value(2).toString();
            key.referenceTable=row.value(3).toString();
            key.onDelete=row.value(5).toString();
            key.enabled=row.value(6).toString()=="YES";
            if (!key.enabled) key.protectedReason="非强制 Spanner 外键由原生 SQL 保留。";
            table.objects<<key;
        }
        table.objects.back().columns<<row.value(1).toString();
        table.objects.back().referenceColumns<<row.value(4).toString();
    }
    return table;
}

QStringList spannerTableChanges(const ConnectionProfile& profile,const TableDefinition& before,const TableDefinition& after) {
    if (after.node.kind!="table" || after.columns.isEmpty()) fail("请选择 Spanner 原生表并填写字段。");
    const auto name=spannerObjectName(profile,after.node);
    const auto driver=profile.driver;
    const bool postgres=driver==K::SpannerPostgres;
    if (!after.comment.isEmpty()) fail("当前 Spanner 表结构编辑不接收表注释。");
    const auto keys=primary(after);
    QStringList statements;
    if (!before.exists) {
        QStringList items;
        for (const auto& field : after.columns) items<<declaration(field,driver);
        for (const auto& object : after.objects)
            if (object.kind!=TableObjectKind::Index) items<<constraint(profile,after.node,object);
        const auto key="PRIMARY KEY ("+columns(keys,driver)+")";
        if (postgres) items << key;
        statements<<"CREATE TABLE "+name+" (\n    "+items.join(",\n    ")+"\n)"+(postgres ? QString{} : " "+key);
        for (const auto& index : after.objects)
            if (index.kind==TableObjectKind::Index) statements<<indexDdl(profile,after.node,index);
        return statements;
    }
    if (name!=spannerObjectName(profile,before.node)) fail("请使用单独的 Spanner 重命名操作。");
    if (keys!=primary(before)) fail("Spanner 创建后不能修改已有表的主键。");
    const auto prefix="ALTER TABLE "+name+" ";
    for (const auto& old : before.objects) {
        if (after.objects.contains(old)) continue;
        if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
        if (old.kind==TableObjectKind::Index) {
            auto index=before.node;
            index.object=old.name;
            statements<<"DROP INDEX "+spannerObjectName(profile,index);
        } else statements<<prefix+"DROP CONSTRAINT "+identifier(old.name,driver);
    }
    QSet<QString> kept;
    for (const auto& col : after.columns) {
        if (col.originalName.isEmpty()) { statements<<prefix+"ADD COLUMN "+declaration(col,driver); continue; }
        const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& field) {
            return field.name==col.originalName;
        });
        if (old==before.columns.cend() || kept.contains(col.originalName)) fail("请重新读取 Spanner 表结构。");
        kept.insert(col.originalName);
        if (*old==col) continue;
        if (col.name!=old->name || old->primaryKey || !old->protectedReason.isEmpty() || old->autoIncrement ||
            col.generatedExpression!=old->generatedExpression || col.generation!=old->generation ||
            col.autoIncrement!=old->autoIncrement || col.comment!=old->comment ||
            col.collation!=old->collation || col.attributes!=old->attributes)
            fail("Spanner 在线字段编辑需要保留原名、主键、生成与标识定义。");
        const auto column=identifier(col.name,driver);
        const auto change=prefix+"ALTER COLUMN "+column;
        if (col.type!=old->type || col.nullable!=old->nullable) {
            if (postgres) statements<<change+" TYPE "+typeName(col.type,driver)+", ALTER COLUMN "+column+
                (col.nullable ? " DROP NOT NULL" : " SET NOT NULL");
            else statements<<change+" "+columnType(col,driver);
        }
        if (col.defaultExpression!=old->defaultExpression)
            statements<<change+(col.defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT ("+expression(col.defaultExpression,driver)+")");
    }
    for (const auto& old : before.columns) {
        if (kept.contains(old.name)) continue;
        if (!old.protectedReason.isEmpty() || old.primaryKey) fail("Spanner 主键和隐藏字段必须保留。");
        statements<<prefix+"DROP COLUMN "+identifier(old.name,driver);
    }
    for (const auto& object : after.objects) {
        if (before.objects.contains(object)) continue;
        if (object.kind==TableObjectKind::Index) statements<<indexDdl(profile,after.node,object);
        else statements<<prefix+"ADD "+constraint(profile,after.node,object);
    }
    return statements;
}

QStringList spannerTableDdl(Database& db,const ConnectionProfile& profile,const CatalogNode& node,const Cancellation& cancel) {
    const auto table=readSpannerTable(db,profile,node,cancel,true);
    QStringList result{table.rawSql};
    const bool postgres=profile.driver==K::SpannerPostgres;
    QSet<QString> indexes;
    for (const auto& index : table.objects)
        if (index.kind==TableObjectKind::Index && !index.constraint) indexes.insert(index.name);
    for (const auto& ddl : readSpannerDatabaseDdl(db,cancel)) {
        const auto identity=ddlIdentity(ddl,"INDEX",profile.driver);
        if (identity.isEmpty()) continue;
        const auto schema=identity.size()==2 ? identity.front() : QString{};
        const auto owner=postgres ? [&] {
            const auto bytes=ddl.toUtf8();
            const auto tokens=ddlTokens(bytes,profile.driver);
            const auto index=createName(bytes,tokens,"INDEX");
            return tokenText(bytes,tokens,index.next).compare("ON",Qt::CaseInsensitive)==0 ?
                nameAt(bytes,tokens,index.next+1).parts : QStringList{};
        }() : QStringList{};
        if ((!postgres && schema==node.schema) || (postgres && (owner==QStringList{node.schema,node.object} ||
            (node.schema=="public" && owner==QStringList{node.object})))) {
            if (indexes.remove(identity.last())) result<<ddl;
        }
    }
    if (!indexes.isEmpty()) fail("Spanner 未返回完整的用户索引定义。");
    return result;
}

QStringList spannerTableCopySql(const ConnectionProfile& profile,const CatalogNode& source,
                               const CatalogNode& destination,const QStringList& definitions) {
    if (source.kind!="table" || source.schema!=destination.schema || definitions.isEmpty() ||
        source.object.compare(destination.object,Qt::CaseInsensitive)==0 || isSystemCatalogNode(profile.driver,source))
        fail("请选择源 Schema 中不同的 Spanner 用户表名。");
    spannerObjectName(profile,source);
    const auto target=spannerObjectName(profile,destination);
    const auto sourceIdentity=identity(source);
    const bool postgres=profile.driver==K::SpannerPostgres;
    const auto sameTable=[&](const QStringList& parts) {
        return parts==sourceIdentity || (postgres && source.schema=="public" && parts==QStringList{source.object});
    };
    QStringList commands;
    for (const auto& definition : definitions) {
        auto bytes=definition.toUtf8();
        std::string error;
        if (!sql::isSingleStatement(bytes.toStdString(),scriptDialect(profile.driver),error))
            fail("Spanner 原生结构包含多个语句。");
        const auto tokens=ddlTokens(bytes,profile.driver);
        const auto word=[&](int i) { return tokenText(bytes,tokens,i).toUpper(); };
        const bool table=commands.isEmpty();
        const auto created=createName(bytes,tokens,table?"TABLE":"INDEX");
        if (created.parts.isEmpty() || word(1)=="OR" || (table && word(2)=="IF"))
            fail("Spanner 返回了不适合安全复制的结构。");
        struct Edit { qsizetype begin,end; QByteArray value; };
        QVector<Edit> edits;
        const auto replace=[&](const DdlName& name,const QString& value) {
            if (name.parts.isEmpty()) fail("Spanner 原生结构中的对象名无法识别。");
            edits<<Edit{name.begin,name.end,value.toUtf8()};
        };
        if (table) {
            if (!sameTable(created.parts) || word(created.next)!="(")
                fail("Spanner 原生结构与源表不一致。");
            replace(created,target);
            for (int i=created.next;i<tokens.size();++i) {
                if (tokens[i].kind!=sql::TokenKind::Word) continue;
                if (word(i)=="SYNONYM") fail("请先在 SQL 草稿中选择新的表同义词。");
                if (word(i)=="CONSTRAINT") {
                    const auto name=nameAt(bytes,tokens,i+1);
                    replace(name,identifier(copyObjectName(destination,name.parts.value(0),"constraint",profile.driver),profile.driver));
                    i=name.next-1;
                } else if (word(i)=="REFERENCES") {
                    const auto name=nameAt(bytes,tokens,i+1);
                    if (sameTable(name.parts)) replace(name,target);
                }
            }
        } else {
            const auto indexed=nameAt(bytes,tokens,created.next+1);
            if (word(created.next)!="ON" || !sameTable(indexed.parts) ||
                (!postgres && created.parts.size()!=sourceIdentity.size()))
                fail("Spanner 索引与源表不一致。");
            auto index=destination;
            index.object=copyObjectName(destination,created.parts.last(),"index",profile.driver);
            replace(created,postgres ? identifier(index.object,profile.driver) : spannerObjectName(profile,index));
            replace(indexed,target);
        }
        std::sort(edits.begin(),edits.end(),[](const Edit& left,const Edit& right) { return left.begin>right.begin; });
        for (const auto& edit : edits) bytes.replace(edit.begin,edit.end-edit.begin,edit.value);
        commands<<QString::fromUtf8(bytes);
    }
    return commands;
}

QString exportSpannerSchema(const ConnectionProfile& profile,const CatalogNode& node,const QString& path,
                             const TaskContext& context) {
    try {
        if (node.kind!="schema" || path.isEmpty() || isSystemCatalogNode(profile.driver,node))
            fail("请选择 Spanner 用户 Schema 与目标 SQL 文件。");
        auto target=profile;
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        const auto statements=readSpannerDatabaseDdl(*db,context.cancel);
        const bool postgres=profile.driver==K::SpannerPostgres;
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto heading=QString("-- Spanner Schema: %1\n-- Prepare shared roles and objects in referenced schemas before applying.\n\n")
            .arg(node.schema.isEmpty()?QString("default"):node.schema).toUtf8();
        if (output.write(heading)!=heading.size()) fail(output.errorString());
        int count=0;
        for (auto statement : statements) {
            if (context.cancel->load()) fail("Spanner 导出已停止。");
            bool match=ddlIdentity(statement,"SCHEMA",profile.driver)==QStringList{node.schema};
            if (!match) for (const auto& kind : {QString("TABLE"),QString("INDEX"),QString("VIEW"),
                    QString("SEQUENCE"),QString("FUNCTION"),QString("MODEL"),QString("SYNONYM"),QString("QUEUE"),QString("CHANGE STREAM")}) {
                auto identity=ddlIdentity(statement,kind,profile.driver);
                if (identity.isEmpty()) continue;
                if (postgres && kind=="INDEX") {
                    const auto bytes=statement.toUtf8();
                    const auto tokens=ddlTokens(bytes,profile.driver);
                    const auto index=createName(bytes,tokens,"INDEX");
                    if (tokenText(bytes,tokens,index.next).compare("ON",Qt::CaseInsensitive)==0)
                        identity=nameAt(bytes,tokens,index.next+1).parts;
                }
                if (!identity.isEmpty() && (identity.size()==2 ? identity.front() : postgres ? QString("public") : QString{})==node.schema) {
                    match=true;
                    break;
                }
            }
            if (!match) continue;
            statement=statement.trimmed();
            if (!statement.endsWith(';')) statement+=';';
            const auto bytes=(statement+"\n\n").toUtf8();
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
            if (context.report) context.report({++count,0,TaskUnit::Rows,"正在导出 Spanner 结构"});
            else ++count;
        }
        if (count==0 && !(postgres && node.schema=="public")) fail("Spanner 未返回该 Schema 的定义。");
        if (context.cancel->load()) fail("Spanner 导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

MetadataSnapshot collectSpannerMetadata(Database& db,const ConnectionProfile& profile,const QString& schema,
                                        const Cancellation& cancel,bool code) {
    MetadataSnapshot out;
    out.driver=profile.driver;
    const bool postgres=profile.driver==K::SpannerPostgres;
    out.profileId=profile.id;
    out.identity=metadataIdentity(profile);
    out.database=profile.database;
    out.schema=schema;
    out.key=metadataKey(profile,out.database,schema);
    out.serverVersion=db.serverVersion();
    if (!schema.isEmpty()) out.searchPath<<schema;
    const auto add=[&](const QString& kind,const QString& name,const QString& type={}) -> MetadataObject& {
        MetadataObject object;
        object.kind=kind;
        object.name=name;
        object.type=type;
        object.schema=schema;
        object.database=profile.database;
        object.key=metadataObjectFingerprint(kind,schema,name);
        out.objects<<std::move(object);
        return out.objects.back();
    };
    if (!schema.isEmpty()) add("schema",schema);
    QHash<QString,qsizetype> tableOffsets;
    const auto tables=executeCatalog(db,"SELECT TABLE_NAME,TABLE_TYPE FROM INFORMATION_SCHEMA.TABLES "
        "WHERE TABLE_SCHEMA=? AND TABLE_TYPE IN ('BASE TABLE','VIEW') ORDER BY TABLE_NAME",{schema},cancel);
    for (const auto& row : tables.rows) {
        const auto name=row.value(0).toString();
        const auto type=row.value(1).toString();
        if (name.isEmpty()) continue;
        tableOffsets.insert(name,out.objects.size());
        add(type=="VIEW"?"view":"table",name,type);
    }
    const auto columns=executeCatalog(db,"SELECT TABLE_NAME,COLUMN_NAME,SPANNER_TYPE,ORDINAL_POSITION "
        "FROM INFORMATION_SCHEMA.COLUMNS WHERE TABLE_SCHEMA=? "+
        QString(postgres ? "" : "AND IS_HIDDEN='FALSE' ")+"ORDER BY TABLE_NAME,ORDINAL_POSITION",{schema},cancel);
    for (const auto& row : columns.rows) {
        const auto index=tableOffsets.value(row.value(0).toString(),-1);
        if (index<0) continue;
        MetadataColumn column;
        column.name=row.value(1).toString();
        column.type=row.value(2).toString();
        column.ordinal=row.value(3).toInt();
        out.objects[index].columns<<column;
    }
    const auto indexes=executeCatalog(db,"SELECT TABLE_NAME,INDEX_NAME,INDEX_TYPE FROM INFORMATION_SCHEMA.INDEXES "
        "WHERE TABLE_SCHEMA=? AND INDEX_TYPE<>'PRIMARY_KEY' AND "+
        QString(postgres ? "SPANNER_IS_MANAGED='NO'" : "NOT SPANNER_IS_MANAGED")+" ORDER BY TABLE_NAME,INDEX_NAME",{schema},cancel);
    for (const auto& row : indexes.rows) {
        auto& index=add("index",row.value(1).toString(),row.value(2).toString());
        index.packageName=row.value(0).toString();
        index.key=metadataObjectFingerprint("index",schema,index.packageName+"."+index.name);
    }
    if (postgres) out.routinesComplete=true;
    else if (!schema.isEmpty()) {
        try {
            for (const auto& statement : readSpannerDatabaseDdl(db,cancel)) {
                const auto identity=ddlIdentity(statement,"FUNCTION",profile.driver);
                if (identity.size()==2 && identity.front()==schema) {
                    auto& routine=add("function",identity.last());
                    if (code) routine.definition=statement;
                }
            }
            out.routinesComplete=true;
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            out.objectWarning=QString::fromUtf8(error.what());
        }
    }
    out.tablesComplete=true;
    out.columnsComplete=true;
    out.definitionsRead=true;
    out.definitionsComplete=code && out.routinesComplete;
    out.commentsRead=out.commentsComplete=true;
    out.verified=true;
    out.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return out;
}
}
