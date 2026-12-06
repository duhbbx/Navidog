#include "navidog/manticore.hpp"
#include "navidog/sql.hpp"

#include <QJsonDocument>
#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

CatalogNode child(const CatalogNode& parent, const QString& kind, const QString& name, bool expandable = false) {
    auto node=parent;
    node.kind=kind;
    node.name=name;
    node.expandable=expandable;
    return node;
}

QueryResult metadata(Database& database,const QString& sql,const Cancellation& cancel,int rows=4096) {
    const auto result=database.execute(sql,{rows,8*1024*1024,512*1024},cancel);
    if (result.cancelled || cancel->load()) fail("Manticore 目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Manticore 目录超过读取限制。");
    return result;
}

QString schemaType(QString type) {
    type=type.trimmed().toUpper();
    if (type=="FIELD") return "TEXT";
    if (type=="INTEGER" || type=="UINT") return "INT";
    if (type=="MVA") return "MULTI";
    if (type=="MVA64") return "MULTI64";
    if (type=="BOOLEAN") return "BOOL";
    if (QStringList{"VARCHAR","CHAR","VARBINARY","BINARY","TINYTEXT","MEDIUMTEXT","LONGTEXT"}.contains(type)) return "STRING";
    if (QStringList{"TINYINT","SMALLINT","MEDIUMINT"}.contains(type)) return "BIGINT";
    return type;
}

QString columnSql(const TableColumn& column) {
    const auto name=manticoreCreatedName(column.name);
    const auto type=schemaType(column.type);
    const auto attributes=column.attributes.trimmed().toLower();
    static const QSet<QString> types{"INT","BIGINT","FLOAT","BOOL","MULTI","MULTI64","JSON","STRING","TEXT","TIMESTAMP","UUID"};
    if (!types.contains(type) || (type=="UUID" && name!="id") ||
        (name=="id" && type!="BIGINT" && type!="UUID") || (column.primaryKey && name!="id"))
        fail("请选择原生 Manticore 字段类型。文档 ID 使用 BIGINT 或 UUID。");
    if (!column.defaultExpression.isEmpty() || !column.generatedExpression.isEmpty() ||
        !column.collation.isEmpty() || !column.comment.isEmpty()) fail("Manticore 字段由原生类型和存储属性定义。");
    QString options;
    if (!attributes.isEmpty()) {
        if ((type=="TEXT" || type=="STRING") &&
            QStringList{"indexed","stored","indexed stored","indexed attribute","stored indexed","attribute"}.contains(attributes))
            options=" "+attributes.toUpper();
        else if (type=="JSON" && attributes=="secondary_index='1'") options=" "+attributes;
        else if (type!="UUID" && name!="id" && attributes=="engine='columnar'") options=" "+attributes;
        else fail("此字段类型不支持所选 Manticore 存储属性。");
    }
    return manticoreName(name,true)+" "+type+options;
}
}

QString manticoreCreatedName(QString name) {
    for (qsizetype i=0;i<name.size();++i) {
        const auto character=name.at(i).unicode();
        if (character>='A' && character<='Z') name[i]=QChar(character+('a'-'A'));
    }
    return name;
}

bool manticoreReadOnlySql(const QString& statement) {
    const auto utf8=statement.toStdString();
    const auto parsed=sql::lex(utf8,sql::Dialect::MySQL);
    if (!parsed.diagnostics.empty()) return false;
    bool first=true;
    bool sawRead=false;
    for (const auto& token : parsed.tokens) {
        const auto source=QByteArray::fromRawData(utf8.data()+token.begin,int(token.end-token.begin));
        if (token.kind==sql::TokenKind::Comment) {
            if (source.startsWith("/*!")) return false;
            continue;
        }
        if (token.kind==sql::TokenKind::Symbol && source==";") {
            first=true;
            continue;
        }
        const auto word=token.kind==sql::TokenKind::Word ? source.toUpper() : QByteArray{};
        if (first && word!="SELECT" && word!="SHOW" && word!="DESCRIBE" && word!="DESC" && word!="EXPLAIN") return false;
        if (first) sawRead=true;
        if (word=="INTO" || word=="OUTFILE" || word=="DUMPFILE") return false;
        first=false;
    }
    return sawRead;
}

QString manticoreName(const QString& name,bool column) {
    if (column && (name.compare("@timestamp",Qt::CaseInsensitive)==0 || name.compare("@version",Qt::CaseInsensitive)==0)) return "`"+name+"`";
    static const QRegularExpression safe(R"(\A(?:[A-Za-z0-9_]|[^\x00-\x7f\p{C}\p{Z}\s])+\z)");
    static const QRegularExpression numeric(R"(\A[0-9]+\z)");
    if (name.toUtf8().size()>200 || !safe.match(name).hasMatch() || numeric.match(name).hasMatch())
        fail("请输入有效的 Manticore 对象名。");
    return "`"+name+"`";
}

QString manticoreTableName(const CatalogNode& node) {
    if (!node.database.isEmpty() || !node.schema.isEmpty()) fail("Manticore 表没有数据库或 Schema 限定。");
    if (node.object.startsWith("system.")) return "system."+manticoreName(node.object.mid(7));
    return manticoreName(node.object);
}

QString manticoreText(const QString& input) {
    if (input.contains(QChar(0))) fail("Manticore 文本不能包含 NUL 字符。");
    auto text=input;
    text.replace("\\","\\\\");
    text.replace("'","\\'");
    return "'"+text+"'";
}

QString manticoreValue(const QVariant& value,const TableColumn& column,bool predicate) {
    const auto type=schemaType(column.type.section(' ',0,0));
    if (!value.isValid() || value.isNull()) {
        if (predicate) fail("Manticore 筛选需要具体值。");
        fail("Manticore 文档字段不接受 SQL NULL。请选择使用字段默认值。");
    }
    const auto input=value.toString();
    if (type=="TEXT" || type=="STRING") return manticoreText(input);
    if (type=="UUID") {
        static const QRegularExpression uuid(R"(\A[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}\z)");
        if (!uuid.match(input).hasMatch()) fail("Manticore 文档 ID 需要有效 UUID。");
        return manticoreText(input);
    }
    if (type=="JSON") {
        QJsonParseError error;
        const auto document=QJsonDocument::fromJson(input.toUtf8(),&error);
        if (error.error!=QJsonParseError::NoError || document.isNull()) fail("JSON 属性需要完整的对象或数组。");
        return manticoreText(input);
    }
    if (type=="BOOL") {
        if (input=="1" || input.compare("true",Qt::CaseInsensitive)==0) return "1";
        if (input=="0" || input.compare("false",Qt::CaseInsensitive)==0) return "0";
        fail("布尔属性只接受 true、false、1 或 0。");
    }
    if (type=="DECIMAL") {
        static const QRegularExpression number(R"(\A[+-]?[0-9]+(?:\.[0-9]+)?\z)");
        if (input.size()>100 || !number.match(input).hasMatch()) fail("Manticore 定点数属性需要有效十进制数。");
        return input;
    }
    if (type=="FLOAT" || type=="DOUBLE") {
        bool valid=false;
        const auto number=type=="FLOAT" ? double(input.toFloat(&valid)) : input.toDouble(&valid);
        if (!valid || !std::isfinite(number)) fail("Manticore 浮点属性超出范围。");
        return QString::number(number,'g',type=="FLOAT" ? std::numeric_limits<float>::max_digits10 : std::numeric_limits<double>::max_digits10);
    }
    if (type=="MULTI" || type=="MULTI64" || type=="FLOAT_VECTOR") {
        auto list=input.trimmed();
        if ((list.startsWith('[') && list.endsWith(']')) || (list.startsWith('(') && list.endsWith(')')))
            list=list.mid(1,list.size()-2).trimmed();
        QStringList output;
        if (!list.isEmpty()) {
            const auto values=list.split(',');
            if (values.size()>65536) fail("Manticore 多值属性超出读取范围。");
            TableColumn member;
            member.type=type=="FLOAT_VECTOR" ? "FLOAT" : type=="MULTI" ? "INT" : "BIGINT";
            for (const auto& entry : values) output<<manticoreValue(entry.trimmed(),member);
        }
        return "("+output.join(',')+")";
    }
    if (type=="INT" || type=="BIGINT" || type=="TIMESTAMP") {
        bool signedOk=false;
        auto signedValue=input.toLongLong(&signedOk);
        if (type=="TIMESTAMP" && !signedOk) {
            const auto timestamp=QDateTime::fromString(input,Qt::ISODate);
            if (timestamp.isValid()) {
                signedOk=true;
                signedValue=timestamp.toSecsSinceEpoch();
            }
        }
        if (column.name=="id" && type=="BIGINT") {
            if (signedOk && signedValue<0) return predicate ? QString::number(signedValue) : QString::number(quint64(signedValue));
            bool unsignedOk=false;
            const auto unsignedValue=input.toULongLong(&unsignedOk);
            if (!unsignedOk || unsignedValue==0) fail("文档 ID 需要非零的 64 位整数。");
            return QString::number(unsignedValue);
        }
        if (!signedOk || (type!="BIGINT" && (signedValue<0 || signedValue>std::numeric_limits<quint32>::max())))
            fail("Manticore 整数属性超出范围。");
        return QString::number(signedValue);
    }
    fail("无法将该 Manticore 类型写入 SQL。");
}

bool manticoreLocalRt(const CatalogNode& node) {
    return node.database.isEmpty() && node.schema.isEmpty() && !node.object.startsWith("system.") &&
           node.tableProperties.value("manticoreType").toString()=="rt";
}

bool manticoreStoredColumn(const TableColumn& column) {
    return column.type!="TEXT" || column.attributes.contains("stored",Qt::CaseInsensitive);
}

bool manticoreWritableColumn(const TableColumn& column) {
    static const QSet<QString> types{"INT","BIGINT","FLOAT","BOOL","JSON","STRING","TEXT","TIMESTAMP",
                                    "DOUBLE","DECIMAL","MULTI","MULTI64","FLOAT_VECTOR","UUID"};
    return manticoreStoredColumn(column) && types.contains(column.type.section(' ',0,0));
}

QString manticorePreview(const CatalogNode& node,bool definition) {
    if (node.kind=="nativeWireInfo" || node.kind=="connection") return "SHOW STATUS LIKE 'version'";
    if (node.kind=="tables") return "SHOW TABLES";
    if (node.kind=="functions" || node.kind=="function") return "SHOW PLUGINS";
    if (node.kind=="materializedViews") return "SHOW MVS";
    if (node.kind=="materializedView") return "SHOW MV "+manticoreName(node.object);
    if (node.kind=="manticoreAccounts") return "SHOW USERS";
    if (node.kind=="manticoreAccount") return "SHOW PERMISSIONS FOR "+manticoreText(node.object);
    const auto name=manticoreTableName(node);
    if (node.kind=="table") return definition ? "SHOW CREATE TABLE "+name : "SELECT * FROM "+name+" LIMIT 200";
    if (node.kind=="indexes" || node.kind=="index") return "SHOW TABLE "+name+" INDEXES";
    return "DESCRIBE "+name;
}

ManticoreIngestionView readManticoreIngestionView(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=metadata(db,manticorePreview(node,true),cancel,2);
    if (result.rows.size()!=1 || result.rows.front().value(0).toString()!=node.object)
        fail("Manticore 未返回当前视图的摄取定义。");
    const auto ddl=result.rows.front().value(1).toString().toStdString();
    const auto parsed=sql::lex(ddl,sql::Dialect::MySQL);
    QStringList parts;
    QVector<std::size_t> offsets;
    for (const auto& token : parsed.tokens) {
        if (token.kind==sql::TokenKind::Comment) continue;
        parts<<QString::fromUtf8(ddl.data()+token.begin,int(token.end-token.begin));
        offsets<<token.begin;
        if (parts.size()==8) break;
    }
    const bool shortForm=parts.value(1).compare("MV",Qt::CaseInsensitive)==0;
    const bool longForm=parts.value(1).compare("MATERIALIZED",Qt::CaseInsensitive)==0 &&
        parts.value(2).compare("VIEW",Qt::CaseInsensitive)==0;
    const int name=shortForm ? 2 : 3;
    auto view=parts.value(name), target=parts.value(name+2);
    if (view.startsWith('`') && view.endsWith('`')) view=view.mid(1,view.size()-2);
    if (target.startsWith('`') && target.endsWith('`')) target=target.mid(1,target.size()-2);
    if (!parsed.diagnostics.empty() || parts.value(0).compare("CREATE",Qt::CaseInsensitive)!=0 ||
        (!shortForm && !longForm) || view!=node.object ||
        parts.value(name+1).compare("TO",Qt::CaseInsensitive)!=0 ||
        parts.value(name+3).compare("AS",Qt::CaseInsensitive)!=0 || parts.value(name+4).compare("SELECT",Qt::CaseInsensitive)!=0)
        fail("无法识别 Manticore 物化视图的目标表和转换脚本。");
    manticoreName(target);
    const auto selectBegin=offsets[name+4];
    return {result.rows.front().value(1).toString(),
            QString::fromUtf8(ddl.data()+selectBegin,qsizetype(ddl.size()-selectBegin)),
            target,result.rows.front().value(2).toString()=="1"};
}

QString manticoreMaterializedTarget(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    return readManticoreIngestionView(db,node,cancel).target;
}

CatalogResult loadManticoreCatalog(Database& db,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult result;
    if (cancel->load()) { result.cancelled=true; return result; }
    if (parent.kind=="connection") {
        result.nodes={child(parent,"tables","搜索表",true),child(parent,"functions","UDF",true),
                      child(parent,"materializedViews","物化视图",true),child(parent,"manticoreAccounts","用户与权限",true),
                      child(parent,"nativeWireInfo","服务信息")};
        return result;
    }
    if (parent.kind=="table") {
        result.nodes={child(parent,"columns","字段",true),child(parent,"indexes","二级索引",true)};
        return result;
    }
    const auto kind=parent.kind;
    if (!QStringList{"tables","columns","indexes","functions","materializedViews","manticoreAccounts"}.contains(kind)) return result;
    try {
        const auto rows=metadata(db,manticorePreview(parent),cancel);
        QSet<QString> names;
        for (const auto& row : rows.rows) {
            if (kind=="functions" && row.value(0).toString().compare("udf",Qt::CaseInsensitive)!=0) continue;
            const auto name=row.value(kind=="functions" ? 1 : 0).toString();
            if (name.isEmpty() || names.contains(name)) continue;
            names.insert(name);
            const QString type=kind=="tables" ? "table" : kind=="columns" ? "column" : kind=="indexes" ? "index" :
                               kind=="functions" ? "function" : kind=="materializedViews" ? "materializedView" : "manticoreAccount";
            auto node=child(parent,type,name,type=="table");
            if (type=="column" || type=="index") node.key=name;
            else node.object=name;
            node.detail=row.value(type=="function" ? 4 : 1).toString();
            if (type=="table") node.tableProperties["manticoreType"]=node.detail.toLower();
            if (type=="column") {
                TableColumn column;
                column.type=node.detail=schemaType(node.detail);
                column.attributes=row.value(2).toString();
                node.tableProperties["manticoreUnstored"]=!column.attributes.isEmpty() && !manticoreStoredColumn(column);
            }
            if (type=="function") node.tableProperties["library"]=row.value(2).toString();
            result.nodes<<std::move(node);
        }
    } catch(const std::exception& error) {
        result.cancelled=cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(error.what());
    }
    return result;
}

TableDefinition readManticoreTable(Database& db,const CatalogNode& node,const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=node;
    const auto name=manticoreTableName(node);
    const auto kind=metadata(db,"SHOW TABLES LIKE "+manticoreText(node.object),cancel);
    table.node.tableProperties.remove("manticoreType");
    for (const auto& row : kind.rows) if (row.value(0).toString()==node.object)
        table.node.tableProperties["manticoreType"]=row.value(1).toString().toLower();
    if (!table.node.tableProperties.contains("manticoreType")) fail("未读取到当前 Manticore 表的类型。");
    const auto columns=metadata(db,"DESCRIBE "+name,cancel);
    QSet<QString> names;
    for (const auto& row : columns.rows) {
        const auto field=row.value(0).toString();
        if (field.isEmpty() || names.contains(field)) continue;
        names.insert(field);
        TableColumn column;
        column.name=column.originalName=field;
        column.type=schemaType(row.value(1).toString());
        column.attributes=row.value(2).toString().trimmed();
        column.nullable=column.type=="JSON";
        if (field=="id") {
            column.primaryKey=1;
            column.autoIncrement=true;
            column.protectedReason="Manticore 文档 ID 固定且可自动生成。";
        }
        table.columns<<std::move(column);
    }
    if (table.columns.isEmpty()) fail("Manticore 未返回此表的字段目录。");
    table.exists=true;
    if (details || manticoreLocalRt(table.node)) {
        const auto ddl=metadata(db,"SHOW CREATE TABLE "+name,cancel,2);
        if (ddl.rows.size()!=1 || ddl.rows.front().value(0).toString()!=node.object)
            fail("Manticore 未返回当前表的建表定义。");
        table.rawSql=ddl.rows.front().value(1).toString();
    }
    if (details && manticoreLocalRt(table.node)) {
        const auto indexes=metadata(db,"SHOW TABLE "+name+" INDEXES",cancel);
        for (const auto& row : indexes.rows) {
            TableObject index;
            index.name=index.originalName=row.value(0).toString();
            index.method=row.value(1).toString();
            index.enabled=row.value(2).toBool();
            index.protectedReason="二级索引随字段及磁盘块生成，可用原生命令重建。";
            if (!index.name.isEmpty()) table.objects<<std::move(index);
        }
    }
    table.detailsLoaded=details;
    return table;
}

QString manticoreCreateTable(const TableDefinition& table) {
    auto node=table.node;
    node.object=manticoreCreatedName(node.object);
    if (node.object.startsWith("system.") || table.columns.isEmpty() || !table.objects.isEmpty())
        fail("请选择普通 Manticore 表名并添加至少一个字段。");
    QSet<QString> names;
    QStringList columns;
    for (const auto& column : table.columns) {
        const auto name=manticoreCreatedName(column.name);
        if (names.contains(name)) fail("Manticore 字段名称重复。");
        names.insert(name);
        columns<<columnSql(column);
    }
    auto sql="CREATE TABLE "+manticoreTableName(node)+" (\n  "+columns.join(",\n  ")+"\n)";
    if (!table.engine.isEmpty()) {
        if (table.engine!="rowwise" && table.engine!="columnar") fail("Manticore 存储引擎为 rowwise 或 columnar。");
        sql+=" engine="+manticoreText(table.engine);
    }
    return sql;
}

QStringList manticoreTableChanges(const TableDefinition& before,const TableDefinition& after) {
    if (!before.exists) return {manticoreCreateTable(after)};
    if (!manticoreLocalRt(before.node) || before.node.object!=after.node.object || before.objects!=after.objects || before.engine!=after.engine)
        fail("Manticore 表设计器只修改当前本地实时表的字段。请使用原生目录菜单执行其他变更。");
    const auto prefix="ALTER TABLE "+manticoreTableName(before.node)+" ";
    QSet<QString> retained,names;
    QStringList changes;
    for (const auto& column : after.columns) {
        const auto name=manticoreCreatedName(column.name);
        if (names.contains(name)) fail("Manticore 字段名称重复。");
        names.insert(name);
        if (column.originalName.isEmpty()) { changes<<prefix+"ADD COLUMN "+columnSql(column); continue; }
        retained.insert(column.originalName);
        const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& value){return value.name==column.originalName;});
        if (old==before.columns.cend() || old->name!=column.name) fail("Manticore 没有字段重命名命令。");
        if (*old!=column) {
            auto expected=*old;
            expected.type="BIGINT";
            if (old->type!="INT" || expected!=column || name=="id") fail("Manticore 只允许将 INT 类型扩展为 BIGINT。");
            changes<<prefix+"MODIFY COLUMN "+manticoreName(name,true)+" BIGINT";
        }
    }
    for (const auto& column : before.columns) {
        if (retained.contains(column.name)) continue;
        if (column.name=="id") fail("Manticore 文档 ID 不能删除。");
        changes<<prefix+"DROP COLUMN "+manticoreName(column.name,true);
    }
    return changes;
}
}
