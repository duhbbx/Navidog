#include "databend_table.hpp"
#include "table_design_internal.hpp"
#include "navidog/database_tools.hpp"
#include <QSet>

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::Databend;
using design::fail;

QString ident(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString declarationType(const QString& text) {
    const auto type=text.simplified();
    const auto tokens=design::tokens(type,kind);
    if (tokens.isEmpty() || tokens.front().kind!=sql::TokenKind::Word) fail("请填写 Databend 字段类型。");
    int depth=0;
    static const QSet<QString> attributes{"NULL","NOT","DEFAULT","COMMENT","FIRST","AFTER","AS","VIRTUAL","STORED","CONSTRAINT"};
    for (const auto& token:tokens) {
        if (token.kind==sql::TokenKind::Comment ||
            (!depth && attributes.contains(token.text.toUpper()))) fail("类型栏仅填写数据类型。");
        if (token.kind!=sql::TokenKind::Symbol) continue;
        if (token.text=="(") ++depth;
        else if (token.text==")") --depth;
        else if (!depth || token.text!=",") fail("Databend 数据类型格式无效。");
        if (depth<0) fail("Databend 数据类型括号不匹配。");
    }
    if (depth) fail("Databend 数据类型括号未闭合。");
    return type;
}

QString fieldSql(const TableColumn& column,bool comment) {
    if (column.primaryKey || column.autoIncrement || !column.generatedExpression.isEmpty() || !column.collation.isEmpty())
        fail("Databend 表设计支持常规字段。高级字段请使用原生 SQL。");
    auto result=ident(column.name)+" "+declarationType(column.type)+(column.nullable?" NULL":" NOT NULL");
    if (!column.defaultExpression.trimmed().isEmpty()) {
        design::expression(column.defaultExpression,kind);
        result+=" DEFAULT ("+column.defaultExpression+")";
    }
    if (comment && !column.comment.isEmpty()) result+=" COMMENT "+databendString(column.comment);
    return result;
}

QString fieldList(const TableObject& index,const TableDefinition& table) {
    if (index.kind!=TableObjectKind::Index || index.unique || index.constraint ||
        (!index.method.isEmpty() && index.method!="INVERTED")) fail("此设计器支持 Databend 倒排索引。");
    const auto columns=navidog::parseIdentifierList(index.expression,kind);
    if (columns.isEmpty()) fail("请选择倒排索引字段。");
    for (const auto& name:columns)
        if (std::none_of(table.columns.cbegin(),table.columns.cend(),[&](const auto& c){return c.name==name;}))
            fail("倒排索引字段不存在："+name);
    return formatIdentifierList(columns,kind);
}

void readIndexes(TableDefinition& table) {
    const auto tokens=design::tokens(table.rawSql,kind);
    int depth=0;
    for (qsizetype i=0;i+3<tokens.size();++i) {
        const auto& token=tokens[i];
        if (token.kind==sql::TokenKind::Symbol && token.text=="(") ++depth;
        if (token.kind==sql::TokenKind::Symbol && token.text==")" && --depth==0) break;
        if (depth!=1 || token.kind!=sql::TokenKind::Word || tokens[i+1].text.toUpper()!="INDEX" ||
            (token.text.toUpper()!="INVERTED" && token.text.toUpper()!="NGRAM" &&
             token.text.toUpper()!="VECTOR" && token.text.toUpper()!="SPATIAL") || tokens[i+3].text!="(") continue;
        auto end=i+4;
        for (;end<tokens.size() && tokens[end].text!=")";++end) {}
        if (end==tokens.size()) fail("Databend 索引目录定义不完整。");
        TableObject index;
        index.name=index.originalName=design::unquote(tokens[i+2].text);
        index.method=token.text.toUpper();
        index.expression=design::slice(table.rawSql,tokens[i+3].end,tokens[end].begin);
        if (index.method!="INVERTED" || (end+1<tokens.size() && tokens[end+1].text!="," && tokens[end+1].text!=")"))
            index.protectedReason="专用索引及其选项由原生 SQL 管理。";
        table.objects<<index;
    }
}
}

QString databendString(QString value) {
    if (value.contains(QChar::Null)) fail("Databend SQL 字符串不能包含空字符。");
    value.replace('\\',"\\\\").replace('\'',"''");
    return "'"+value+"'";
}

QString databendScalar(const QVariant& value,const QString& spelling) {
    const bool isNull=!value.isValid() || value.isNull();
    if (isNull) return "NULL";
    auto type=spelling.simplified().toUpper();
    if (type.startsWith("NULLABLE(") && type.endsWith(')')) type=type.mid(9,type.size()-10);
    if (type=="STRING" || type=="VARCHAR" || type=="TEXT" || type.startsWith("VARCHAR("))
        return databendString(value.toString());
    if (type=="BINARY") {
        const auto hex=value.metaType().id()==QMetaType::QByteArray ? QString::fromLatin1(value.toByteArray().toHex()) : value.toString();
        if (!QRegularExpression(R"(^(?:[0-9a-fA-F]{2})*$)").match(hex).hasMatch()) fail("二进制数据需要十六进制文本。");
        return "UNHEX('"+hex+"')";
    }
    if (type=="VARIANT") return "PARSE_JSON("+databendString(value.toString())+")";
    static const QMap<QString,QString> aliases{{"INT8","TINYINT"},{"INT16","SMALLINT"},{"INT32","INT"},{"INT64","BIGINT"},
        {"UINT8","TINYINT UNSIGNED"},{"UINT16","SMALLINT UNSIGNED"},{"UINT32","INT UNSIGNED"},{"UINT64","BIGINT UNSIGNED"},
        {"FLOAT32","FLOAT"},{"FLOAT64","DOUBLE"}};
    type=aliases.value(type,type);
    static const QRegularExpression castable(R"(^(?:(?:TINYINT|SMALLINT|INT|INTEGER|BIGINT)(?: UNSIGNED)?|FLOAT|DOUBLE|BOOLEAN|BOOL|DATE|TIMESTAMP|DATETIME|DECIMAL\([0-9]{1,2},\s*[0-9]{1,2}\))$)");
    if (!castable.match(type).hasMatch()) fail("此 Databend 字段需要转为可导出的标量类型："+spelling);
    return "CAST("+databendString(value.toString())+" AS "+type+")";
}

QString databendTableName(const ConnectionProfile& p,const CatalogNode& node) {
    return ident(node.database.isEmpty() ? (p.database.isEmpty()?QString("default"):p.database) : node.database)+"."+ident(node.object);
}

TableDefinition readDatabendTable(Database& db,const ConnectionProfile& p,const CatalogNode& node,
                                  const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=node;
    if (table.node.database.isEmpty())
        table.node.database=p.database.isEmpty()?design::read(db,"SELECT current_database()",cancel).rows.value(0).value(0).toString():p.database;
    const auto target=databendTableName(p,table.node);
    const auto isView=node.kind=="view" || node.kind=="materializedView";
    const auto native=design::read(db,"SHOW CREATE "+QString(node.kind=="materializedView"?"MATERIALIZED VIEW ":"TABLE ")+target,cancel);
    if (native.rows.size()!=1) fail("未读取到 Databend 原始定义。");
    table.rawSql=native.rows.front().value(1).toString();
    if (table.rawSql.isEmpty()) fail("Databend 未返回完整定义。");
    const auto header=design::read(db,"SELECT table_id,engine,comment FROM system.tables WHERE catalog=current_catalog() AND database="+
        databendString(table.node.database)+" AND name="+databendString(node.object),cancel);
    if (header.rows.size()==1) {
        table.node.key=header.rows.front().value(0).toString();
        table.engine=header.rows.front().value(1).toString();
        table.comment=header.rows.front().value(2).toString();
    } else if (!isView) fail("Databend 表目录不可用或身份不唯一。");
    const auto metadata=design::read(db,"DESCRIBE TABLE "+target,cancel);
    const auto commentIndex=metadata.columns.indexOf("Comment");
    for (const auto& row:metadata.rows) {
        if (row.size()<5) fail("Databend 字段元数据不完整。");
        TableColumn column;
        column.originalName=column.name=row.value(0).toString();
        column.type=row.value(1).toString();
        column.nullable=row.value(2).toString().compare("YES",Qt::CaseInsensitive)==0;
        column.defaultExpression=row.value(3).toString();
        if (commentIndex>=0) column.comment=row.value(commentIndex).toString();
        if (column.defaultExpression=="NULL") column.defaultExpression.clear();
        const auto extra=row.value(4).toString();
        if (!extra.isEmpty()) {
            column.protectedReason="高级字段属性需使用原生 SQL 修改。";
            column.attributes=extra;
        }
        table.columns<<column;
    }
    if (table.columns.isEmpty()) fail("未读取到 Databend 字段。");
    if (details && !isView) readIndexes(table);
    table.exists=true;
    table.detailsLoaded=details;
    return table;
}

QStringList databendTableChanges(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after) {
    if (after.node.kind!="table" || after.columns.isEmpty() || isSystemCatalogNode(kind,after.node))
        fail("请选择用户表并填写字段。");
    const auto name=databendTableName(p,after.node);
    const auto alter="ALTER TABLE "+name+" ";
    const auto indexSql=[&](const TableObject& index,bool replace) {
        return QString(replace?"CREATE OR REPLACE INVERTED INDEX ":"CREATE INVERTED INDEX ")+ident(index.name)+
            " ON "+name+"("+fieldList(index,after)+")";
    };
    QSet<QString> fields,originNames;
    for (const auto& column:after.columns) {
        if (fields.contains(column.name)) fail("字段名重复："+column.name);
        fields.insert(column.name);
        if (!column.originalName.isEmpty()) {
            if (originNames.contains(column.originalName) || std::none_of(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& old){return old.name==column.originalName;})) fail("请重新加载表的字段目录。");
            originNames.insert(column.originalName);
        }
    }
    QSet<QString> indexes;
    for (const auto& index:after.objects) {
        if (indexes.contains(index.name)) fail("索引名重复："+index.name);
        indexes.insert(index.name);
    }
    if (!before.exists) {
        QStringList columns;
        for (const auto& field:after.columns) columns<<fieldSql(field,true);
        auto statement="CREATE TABLE "+name+" (\n    "+columns.join(",\n    ")+"\n) ENGINE=FUSE";
        if (!after.comment.isEmpty()) statement+=" COMMENT="+databendString(after.comment);
        QStringList result{statement};
        for (const auto& index:after.objects) result<<indexSql(index,false);
        return result;
    }
    if (before.engine!="FUSE" || name!=databendTableName(p,before.node))
        fail("此入口只修改普通 FUSE 表。");
    QStringList result,oldOrder,newOrder;
    if (before.comment!=after.comment) result<<alter+"COMMENT = "+databendString(after.comment);
    for (const auto& old:before.columns) {
        const auto current=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& c){return c.originalName==old.name;});
        if (current==after.columns.cend()) {
            if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
            result<<alter+"DROP COLUMN "+ident(old.name);
            continue;
        }
        oldOrder<<old.name;
        if (*current==old) continue;
        if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
        if (old.nullable!=current->nullable || (!old.defaultExpression.isEmpty() && current->defaultExpression.isEmpty()))
            fail("现有字段的可空性及移除默认值需要单独迁移。");
        if (old.name!=current->name) {
            if (std::any_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& c){return c.name==current->name;}))
                fail("目标字段名已存在。");
            result<<alter+"RENAME COLUMN "+ident(old.name)+" TO "+ident(current->name);
        }
        if (old.type!=current->type || old.defaultExpression!=current->defaultExpression) {
            auto definition=fieldSql(*current,false);
            const auto marker=current->nullable?QString(" NULL"):QString(" NOT NULL");
            const auto position=ident(current->name).size()+1+current->type.simplified().size();
            definition.remove(position,marker.size());
            result<<alter+"MODIFY COLUMN "+definition;
        }
        if (old.comment!=current->comment)
            result<<alter+"MODIFY COLUMN "+ident(current->name)+" COMMENT "+databendString(current->comment);
    }
    QString previous;
    for (const auto& field:after.columns) {
        if (!field.originalName.isEmpty()) newOrder<<field.originalName;
        else result<<alter+"ADD COLUMN "+fieldSql(field,true)+(previous.isEmpty()?" FIRST":" AFTER "+ident(previous));
        previous=field.name;
    }
    if (oldOrder!=newOrder) fail("调整已有列的顺序需要结构迁移。");
    for (const auto& old:before.objects) {
        const auto current=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& i){return i.originalName==old.name;});
        if (current!=after.objects.cend() && *current==old) continue;
        if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
        if (current==after.objects.cend() || old.name!=current->name)
            result<<"DROP INVERTED INDEX "+ident(old.name)+" ON "+name;
    }
    for (const auto& index:after.objects) {
        const auto old=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& item){return item.name==index.originalName;});
        if (old==before.objects.cend() || *old!=index)
            result<<indexSql(index,old!=before.objects.cend() && old->name==index.name);
    }
    return result;
}
}
