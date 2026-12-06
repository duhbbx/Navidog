#include "clickhouse_table.hpp"
#include "table_design_internal.hpp"
#include "navidog/database_tools.hpp"
#include <QSet>
#include <QDateTime>
#include <cmath>

namespace navidog {
namespace {
constexpr auto kind = DatabaseKind::ClickHouse;
using design::fail;
using Object = TableObjectKind;

QString identifier(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString stringLiteral(QString value) {
    value.replace('\\',"\\\\").replace('\'',"\\'").replace('\n',"\\n").replace('\r',"\\r").replace(QChar::Null,"\\0");
    return "'" + value + "'";
}

QString fieldSql(const TableColumn& column) {
    const auto type = column.type.trimmed();
    if (type.isEmpty() || !type.front().isLetter() || column.autoIncrement ||
        !column.generatedExpression.isEmpty() || !column.collation.isEmpty())
        fail("请指定 ClickHouse 字段类型。生成列和编码设置可通过 SQL 配置。");
    static const QSet<QString> modifiers{"DEFAULT","CODEC","TTL","ALIAS","MATERIALIZED","COMMENT","EPHEMERAL","NULL","NOT","SETTINGS","AFTER","FIRST"};
    int depth = 0;
    bool first=true;
    for (const auto& token : design::tokens(type,kind)) {
        if (!first && !depth && token.text!="(")
            fail("类型栏只接受单个字段类型。");
        first=false;
        if (token.kind==sql::TokenKind::Comment || (!depth && modifiers.contains(token.text.toUpper())))
            fail("类型栏只接受字段类型。");
        if (token.kind!=sql::TokenKind::Symbol) continue;
        if (token.text=="(") ++depth;
        else if (token.text==")") --depth;
        else if (token.text!="," && token.text!="=") fail("ClickHouse 字段类型格式无效。");
        if (depth<0 || (depth==0 && token.text!=")")) fail("ClickHouse 字段类型格式无效。");
    }
    if (depth!=0) fail("ClickHouse 字段类型未闭合。");
    auto targetType = type;
    static const QRegularExpression outerNullable(R"(^Nullable\s*\((.+)\)$)",QRegularExpression::CaseInsensitiveOption);
    const auto nullable=outerNullable.match(type);
    if (!column.nullable && nullable.hasMatch()) targetType=nullable.captured(1);
    else if (column.nullable && !type.contains(QRegularExpression(R"(\bNullable\s*\()",QRegularExpression::CaseInsensitiveOption)))
        targetType = "Nullable(" + type + ")";
    auto sql = identifier(column.name) + " " + targetType;
    if (!column.defaultExpression.trimmed().isEmpty()) {
        design::expression(column.defaultExpression,kind);
        sql += " DEFAULT (" + column.defaultExpression + ")";
    }
    if (!column.comment.isEmpty()) sql += " COMMENT " + stringLiteral(column.comment);
    return sql;
}

bool mergeTree(const QString& engine) {
    return engine.endsWith("MergeTree");
}

QString targetClause(const TableObject& object) {
    if (object.kind==Object::Check) return "CONSTRAINT " + identifier(object.name);
    if (object.kind==Object::Index) return "INDEX " + identifier(object.name);
    fail("ClickHouse 表设计支持检查约束和跳数索引。");
}

QString objectSql(const TableObject& object, const QString& engine) {
    const auto target = targetClause(object);
    const auto expr = object.expression.trimmed();
    if (expr.isEmpty()) fail("请填写索引或检查约束的表达式。");
    design::expression(expr,kind);
    if (object.kind==Object::Check) return target + " CHECK (" + expr + ")";
    if (!mergeTree(engine) || object.unique || object.constraint) fail("跳数索引需要 MergeTree 系列存储。");
    const auto method = object.method.trimmed().isEmpty() ? QString("minmax") : object.method.trimmed();
    if (!QRegularExpression(R"(^[A-Za-z_][A-Za-z_0-9]*(\([A-Za-z0-9_., +\-]*\))?$)").match(method).hasMatch())
        fail("索引方法请输入 minmax、set(100) 或其他原生方法。");
    bool ok = false;
    const auto granularity = object.predicate.trimmed().isEmpty() ? 1 : object.predicate.toUInt(&ok);
    if ((!object.predicate.trimmed().isEmpty() && !ok) || !granularity)
        fail("跳数索引粒度必须是正整数。");
    return target + " (" + expr + ") TYPE " + method + " GRANULARITY " + QString::number(granularity);
}

QString constraintName(const design::Token& token) {
    if (token.kind!=sql::TokenKind::Identifier) return token.text;
    auto value = token.text.mid(1,token.text.size()-2);
    value.replace("\\`","`").replace("\\\"","\"").replace("\\\\","\\");
    return value;
}

void readChecks(TableDefinition& table) {
    const auto tokens=design::tokens(table.rawSql,kind);
    int depth=0;
    bool started=false;
    for (qsizetype i=0;i+3<tokens.size();++i) {
        const auto& token=tokens[i];
        if (token.kind==sql::TokenKind::Symbol && token.text=="(") {
            ++depth;
            started=true;
        } else if (token.kind==sql::TokenKind::Symbol && token.text==")") {
            if (--depth==0 && started) break;
        }
        if (depth!=1 || token.kind!=sql::TokenKind::Word || token.text.compare("CONSTRAINT",Qt::CaseInsensitive)!=0 ||
            (i>0 && tokens[i-1].text!="(" && tokens[i-1].text!=",") ||
            tokens[i+2].text.compare("CHECK",Qt::CaseInsensitive)!=0) continue;
        auto end=i+3;
        int nested=0;
        for (;end<tokens.size();++end) {
            const auto& item=tokens[end];
            if (item.kind!=sql::TokenKind::Symbol) continue;
            if (item.text=="(") ++nested;
            else if (item.text==")" && nested) --nested;
            else if (!nested && (item.text=="," || item.text==")")) break;
        }
        if (end==tokens.size()) fail("ClickHouse 检查约束定义未闭合。");
        TableObject constraint;
        constraint.kind=Object::Check;
        constraint.name=constraint.originalName=constraintName(tokens[i+1]);
        constraint.expression=design::slice(table.rawSql,tokens[i+3].begin,tokens[end].begin).trimmed();
        table.objects << constraint;
    }
}
}

namespace {
QString scalarType(QString type) {
    type=type.trimmed();
    const auto prefix=type.startsWith("Nullable(")?9:type.startsWith("LowCardinality(")?15:0;
    if (prefix && type.endsWith(')')) return scalarType(type.mid(prefix,type.size()-prefix-1));
    return type;
}
}

bool clickHouseStoredField(const TableColumn& field) {
    return field.generatedExpression.isEmpty() && field.generation.isEmpty();
}

bool clickHouseCachedScalar(const QString& spelling) {
    const auto type=scalarType(spelling);
    static const QRegularExpression supported(R"(^(?:String|FixedString\([0-9]+\)|(?:U?Int)(?:8|16|32|64)|Float(?:32|64)|Bool|Date(?:32)?|DateTime(?:\('[A-Za-z0-9_+:/-]+'\))?)$)");
    return supported.match(type).hasMatch();
}

QString clickHouseCachedValue(const QVariant& value, const QString& spelling) {
    if (!clickHouseCachedScalar(spelling)) fail("ClickHouse 缓存无法无损转换此字段类型："+spelling);
    const auto type=scalarType(spelling);
    if (!value.isValid() || value.isNull())
        return "CAST(NULL AS Nullable(" + type + "))";
    if (type=="String" || type.startsWith("FixedString("))
        return "CAST(unhex('" + QString::fromLatin1(value.toByteArray().toHex()) + "') AS " + type + ")";
    if (type.startsWith("DateTime")) {
        const auto timestamp=QDateTime::fromString(value.toString(),Qt::ISODate);
        if (timestamp.isValid() && timestamp.timeSpec()!=Qt::LocalTime)
            return "CAST(" + QString::number(timestamp.toSecsSinceEpoch()) + " AS " + type + ")";
    }
    if (type.startsWith("Float") && value.metaType().id()==QMetaType::Double) {
        const auto number=value.toDouble();
        if (!std::isfinite(number))
            return "CAST('" + QString(std::isnan(number)?"nan":number<0?"-inf":"inf") + "' AS " + type + ")";
        return "CAST(" + QString::number(number,'g',17) + " AS " + type + ")";
    }
    auto text=value.toString();
    if (type=="Bool" && (text=="0" || text=="1")) text=text=="1"?"true":"false";
    return "CAST(" + stringLiteral(text) + " AS " + type + ")";
}

QString clickHouseTableName(const ConnectionProfile& profile, const CatalogNode& node) {
    const auto database=node.database.isEmpty()?profile.database:node.database;
    return identifier(database.isEmpty()?QString("default"):database) + "." + identifier(node.object);
}

TableDefinition readClickHouseTable(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                                    const Cancellation& cancel, bool details) {
    TableDefinition out;
    out.node=node;
    if (out.node.database.isEmpty()) out.node.database=profile.database;
    if (out.node.database.isEmpty())
        out.node.database=design::read(db,"SELECT currentDatabase()",cancel).rows.value(0).value(0).toString();
    design::name(out.node.database);
    design::name(node.object);
    const auto scope=" WHERE database="+stringLiteral(out.node.database)+" AND ";
    const auto head=design::read(db,"SELECT engine, toString(uuid), create_table_query, comment, primary_key, sorting_key, partition_key "
        "FROM system.tables"+scope+"name="+stringLiteral(node.object),cancel);
    if (head.rows.size()!=1) fail("ClickHouse 表不存在或不可见。");
    const auto& header=head.rows.front();
    out.exists=true;
    out.engine=header.value(0).toString();
    out.node.key=header.value(1).toString();
    out.rawSql=header.value(2).toString();
    out.comment=header.value(3).toString();
    out.node.tableProperties["primaryKeyExpression"]=header.value(4).toString();
    out.node.tableProperties["sortingKeyExpression"]=header.value(5).toString();
    out.node.tableProperties["partitionKeyExpression"]=header.value(6).toString();
    const auto columns=design::read(db,"SELECT name,type,default_kind,default_expression,comment,"
        "is_in_primary_key,is_in_sorting_key,is_in_partition_key,is_in_sampling_key,compression_codec "
        "FROM system.columns"+scope+"table="+stringLiteral(node.object)+" ORDER BY position",cancel);
    int primary=0;
    for (const auto& row : columns.rows) {
        TableColumn field;
        field.name=field.originalName=row.value(0).toString();
        field.type=row.value(1).toString();
        field.nullable=field.type.contains(QRegularExpression(R"(\bNullable\s*\()",QRegularExpression::CaseInsensitiveOption));
        const auto defaultKind=row.value(2).toString();
        if (defaultKind=="DEFAULT") field.defaultExpression=row.value(3).toString();
        else if (!defaultKind.isEmpty()) {
            field.generation=defaultKind;
            field.generatedExpression=row.value(3).toString();
            field.protectedReason="此字段由 ClickHouse 表达式计算。";
        }
        field.comment=row.value(4).toString();
        if (row.value(5).toBool()) field.primaryKey=++primary;
        if (field.primaryKey || row.value(6).toBool() || row.value(7).toBool() || row.value(8).toBool())
            field.protectedReason="此字段参与表的存储键，需要通过原生结构迁移修改。";
        if (!row.value(9).toString().isEmpty()) {
            field.attributes=row.value(9).toString();
            field.protectedReason="此字段有独立压缩编码，需要通过原生 SQL 修改。";
        }
        out.columns << field;
    }
    if (out.columns.isEmpty() || out.rawSql.isEmpty()) fail("ClickHouse 表目录定义不完整。");
    if (!details || node.kind!="table") return out;
    if (mergeTree(out.engine)) {
        const auto indexes=design::read(db,"SELECT name,expr,type_full,granularity FROM system.data_skipping_indices"+
            scope+"table="+stringLiteral(node.object)+" ORDER BY name",cancel);
        for (const auto& row:indexes.rows) {
            TableObject index;
            index.name=index.originalName=row.value(0).toString();
            index.expression=row.value(1).toString();
            index.method=row.value(2).toString();
            index.predicate=row.value(3).toString();
            out.objects << index;
        }
    }
    readChecks(out);
    out.detailsLoaded=true;
    return out;
}

QStringList clickHouseTableChanges(const ConnectionProfile& profile, const TableDefinition& before,
                                   const TableDefinition& after) {
    const auto target=clickHouseTableName(profile,after.node);
    const auto alter="ALTER TABLE " + target + " ";
    if (after.node.kind!="table" || after.columns.isEmpty() || isSystemCatalogNode(kind,after.node))
        fail("请选择普通用户表并添加字段。");
    QSet<QString> names, origins;
    QMap<int, QString> keys;
    for (const auto& field : after.columns) {
        if (names.contains(field.name)) fail("字段名重复："+field.name);
        names.insert(field.name);
        if (!field.originalName.isEmpty()) {
            if (origins.contains(field.originalName) || std::none_of(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& original) { return original.name==field.originalName; })) fail("字段来源发生变化，请重新读取。");
            origins.insert(field.originalName);
        }
        if (field.primaryKey) {
            if (keys.contains(field.primaryKey)) fail("排序键顺序重复。");
            keys.insert(field.primaryKey,identifier(field.name));
        }
    }
    const auto engine=after.engine.trimmed().isEmpty()?QString("MergeTree"):after.engine.trimmed();
    QSet<QPair<Object,QString>> objects;
    for (const auto& item:after.objects) {
        targetClause(item);
        const auto key=qMakePair(item.kind,item.name);
        if (objects.contains(key)) fail("表对象名称重复："+item.name);
        objects.insert(key);
    }
    if (!before.exists) {
        if (engine!="MergeTree" && engine!="Memory") fail("表设计支持创建 MergeTree 或 Memory 表。");
        if (engine=="Memory" && !keys.isEmpty()) fail("Memory 表不使用排序键。");
        QStringList declarations, keySql;
        for (const auto& field:after.columns) {
            if (field.primaryKey && field.nullable) fail("新表排序键字段需设为非空。");
            declarations << fieldSql(field);
        }
        for (const auto& item:after.objects) declarations << objectSql(item,engine);
        for (const auto& key:keys) keySql << key;
        auto sql="CREATE TABLE " + target + " (\n    " + declarations.join(",\n    ") + "\n) ENGINE = " + engine;
        if (engine=="MergeTree") sql += " ORDER BY (" + keySql.join(", ") + ")";
        if (!after.comment.isEmpty()) sql += " COMMENT " + stringLiteral(after.comment);
        return {sql};
    }
    if (target!=clickHouseTableName(profile,before.node) || before.engine!=engine || (!mergeTree(engine) && engine!="Memory"))
        fail("此存储引擎或表标识变更需要通过原生 SQL 编辑。");
    QStringList dropObjects, fields, addObjects;
    for (const auto& item:before.objects) {
        const auto next=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& candidate) {
            return candidate.kind==item.kind && candidate.originalName==item.name;
        });
        if (next==after.objects.cend() || item!=*next) dropObjects << "DROP " + targetClause(item);
    }
    for (const auto& item:after.objects) {
        const auto previous=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& candidate) {
            return candidate.kind==item.kind && candidate.name==item.originalName;
        });
        if (previous==before.objects.cend() || *previous!=item) addObjects << "ADD " + objectSql(item,engine);
    }
    for (const auto& field:before.columns) {
        const auto next=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& item) {
            return item.originalName==field.name;
        });
        if (next==after.columns.cend()) {
            if (!field.protectedReason.isEmpty()) fail(field.protectedReason);
            fields << "DROP COLUMN " + identifier(field.name);
            continue;
        }
        if (field==*next) continue;
        if (!field.protectedReason.isEmpty() || field.primaryKey!=next->primaryKey)
            fail("存储键、生成列或独立编码字段需要使用原生 SQL 迁移。");
        if (field.name!=next->name) {
            if (std::any_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& item) { return item.name==next->name; }))
                fail("字段重命名的目标已被占用。");
            fields << "RENAME COLUMN " + identifier(field.name) + " TO " + identifier(next->name);
        }
        auto renamed=field;
        renamed.name=next->name;
        if (renamed!=*next) {
            fields << "MODIFY COLUMN " + fieldSql(*next);
            if (!field.defaultExpression.isEmpty() && next->defaultExpression.isEmpty())
                fields << "MODIFY COLUMN " + identifier(next->name) + " REMOVE DEFAULT";
            if (!field.comment.isEmpty() && next->comment.isEmpty())
                fields << "COMMENT COLUMN " + identifier(next->name) + " ''";
        }
    }
    QStringList previousOrder, existingOrder;
    for (const auto& field:before.columns)
        if (origins.contains(field.name)) previousOrder << field.name;
    for (const auto& field:after.columns)
        if (!field.originalName.isEmpty()) existingOrder << field.originalName;
    if (previousOrder!=existingOrder) fail("已有字段的顺序需要通过原生 SQL 修改。");
    QString previousName;
    for (const auto& field:after.columns) {
        if (field.originalName.isEmpty()) {
            if (field.primaryKey) fail("已有表的排序键需要通过原生 SQL 迁移。");
            fields << "ADD COLUMN " + fieldSql(field) + (previousName.isEmpty()?" FIRST":" AFTER "+identifier(previousName));
        }
        previousName=field.name;
    }
    QStringList actions=dropObjects+fields+addObjects;
    if (before.comment!=after.comment) actions << "MODIFY COMMENT " + stringLiteral(after.comment);
    if (actions.isEmpty()) return {};
    return {alter+actions.join(",\n    ")};
}
}
