#include "ignite2_objects.hpp"
#include "jdbc_catalog.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/database_tools.hpp"
#include "table_design_internal.hpp"
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QSet>

namespace navidog {
namespace {
using design::fail;
constexpr auto kind=DatabaseKind::Ignite2;

QueryResult metadata(Database& db, const QString& sql, const QVector<QVariant>& args, const Cancellation& cancel) {
    auto result=db.executeBound(sql,args,{10000,16*1024*1024,1048576},cancel);
    if (result.cancelled || cancel->load()) fail("Ignite 2 目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Ignite 2 目录返回不完整。");
    return result;
}

QString identifier(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString tableName(const CatalogNode& node) {
    return identifier(node.schema)+"."+identifier(node.object);
}

QVector<QVariant> cacheRecord(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind!="table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(kind,node)) return {};
    const auto rows=metadata(db,"SELECT t.CACHE_ID,t.CACHE_NAME,t.KEY_TYPE_NAME,t.VALUE_TYPE_NAME,"
        "t.AFFINITY_KEY_COLUMN,c.ATOMICITY_MODE,c.DATA_REGION_NAME,c.CACHE_MODE,c.BACKUPS,t.IS_INDEX_REBUILD_IN_PROGRESS "
        "FROM SYS.TABLES t JOIN SYS.CACHES c ON c.CACHE_ID=t.CACHE_ID AND c.CACHE_NAME=t.CACHE_NAME "
        "WHERE t.SCHEMA_NAME=? AND t.TABLE_NAME=? AND c.CACHE_TYPE='USER'",{node.schema,node.object},cancel);
    return rows.rows.size()==1 && rows.rows.front().size()>=10 ? rows.rows.front() : QVector<QVariant>{};
}

QString cacheIdentity(const CatalogNode& node, const QVector<QVariant>& record) {
    if (record.size()<10 || record[1].toString().isEmpty() ||
        record[2].toString().isEmpty() || record[3].toString().isEmpty()) return {};
    QByteArray encoded;
    QDataStream stream(&encoded,QIODevice::WriteOnly);
    // Ignite 2 includes cache names and type identities, but repeats cache IDs for reused names.
    stream<<node.schema<<node.object<<record.mid(0,6);
    return QString::fromLatin1(QCryptographicHash::hash(encoded,QCryptographicHash::Sha256).toHex());
}

QStringList keyNames(const TableDefinition& table) {
    QStringList names;
    for (const auto position:primaryKeyColumns(table)) names<<table.columns[position].name;
    return names;
}

QString columnSql(const TableColumn& field) {
    if (!ignite2ScalarColumn(field) || !field.attributes.isEmpty() || field.autoIncrement ||
        !field.generatedExpression.isEmpty() || !field.comment.isEmpty() || !field.collation.isEmpty())
        fail("Ignite 2 字段可设置标量类型、常量默认值、空值和主键。");
    design::expression(field.defaultExpression,kind);
    return identifier(field.name)+" "+field.type.simplified().toUpper()+
        (field.nullable && !field.primaryKey ? "" : " NOT NULL")+
        (field.defaultExpression.isEmpty() ? "" : " DEFAULT "+field.defaultExpression);
}

QString nativeDefault(const QVariant& value,const TableColumn& field) {
    if (value.isNull()) return {};
    const auto type=field.type.section('(',0,0).simplified().toUpper();
    if (type.contains("BINARY") || type=="OTHER" || type=="JAVA_OBJECT")
        fail("Ignite 2 目录没有返回可重放的二进制或自定义默认值。");
    if (type=="DATE" || type=="TIME" || type=="TIMESTAMP")
        return type+" "+design::lit(value.toString(),kind);
    if (type.contains("CHAR") || type=="UUID") return design::lit(value.toString(),kind);
    const auto spelling=value.toString();
    static const QRegularExpression literal(R"(\A(?:TRUE|FALSE|[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:E[+-]?[0-9]+)?)\z)",
        QRegularExpression::CaseInsensitiveOption);
    if (!literal.match(spelling).hasMatch()) fail("Ignite 2 目录默认值格式无法安全重放。");
    return spelling;
}

QString indexTerms(const TableObject& value) {
    const auto tokens=design::tokens(value.expression,kind);
    if (tokens.isEmpty() && !value.columns.isEmpty()) return formatIdentifierList(value.columns,kind);
    QStringList fields;
    QSet<QString> used;
    qsizetype i=0;
    while (i<tokens.size()) {
        const auto& token=tokens[i++];
        if (token.kind!=sql::TokenKind::Identifier && token.kind!=sql::TokenKind::Word)
            fail("Ignite 2 索引只支持字段名与 ASC 或 DESC。");
        const auto field=design::unquote(token.text);
        if (used.contains(field)) fail("Ignite 2 索引字段不能重复。");
        used.insert(field);
        auto sql=identifier(field);
        if (i<tokens.size()) {
            const auto order=tokens[i].text.toUpper();
            if (order=="ASC" || order=="DESC") {
                sql+=" "+order;
                ++i;
            }
        }
        fields<<sql;
        if (i<tokens.size() && (tokens[i++].text!="," || i==tokens.size()))
            fail("请用逗号分隔 Ignite 2 索引字段。");
    }
    if (fields.isEmpty()) fail("请选择 Ignite 2 索引字段。");
    return fields.join(", ");
}
}

QString ignite2TableIdentity(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    return cacheIdentity(node,cacheRecord(db,node,cancel));
}

bool ignite2TransactionalTable(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto record=cacheRecord(db,node,cancel);
    if (record.isEmpty() || record[5]!="TRANSACTIONAL" || record[9].toBool() ||
        (!node.key.isEmpty() && cacheIdentity(node,record)!=node.key)) return false;
    const auto capability=db.jdbcMetadata(JdbcMetadata::TransactionSupport,{},{},{1,4096,1024},cancel);
    if (capability.cancelled || cancel->load() || !capability.error.isEmpty() || capability.rows.size()!=1 ||
        !capability.rows.front().value(0).toBool()) return false;
    try {
        const auto engine=db.execute("SELECT QUERY_ENGINE()",{1,4096,1024},cancel);
        return !engine.cancelled && !cancel->load() && engine.error.isEmpty() && engine.rows.size()==1 &&
            engine.rows.front().value(0).toString().compare("calcite",Qt::CaseInsensitive)==0;
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        return false;
    }
}

bool ignite2ScalarColumn(const TableColumn& field) {
    static const QRegularExpression supported(
        R"(\A(?:BOOLEAN|BOOL|TINYINT|SMALLINT|INT(?:EGER)?|BIGINT|REAL|FLOAT|DOUBLE(?: PRECISION)?|UUID|DATE|(?:TIME|TIMESTAMP)(?:\([0-9]\))?|(?:DECIMAL|NUMERIC)(?:\([1-9][0-9]{0,5}(?:,\s*[0-9]{1,5})?\))?|(?:VARCHAR|CHAR|CHARACTER(?: VARYING)?|VARBINARY|BINARY)(?:\([1-9][0-9]{0,9}\))?)\z)");
    return supported.match(field.type.simplified().toUpper()).hasMatch();
}

QString ignite2BoundValue(const QString& marker, QVariant& value, const TableColumn& field) {
    if (!ignite2ScalarColumn(field)) fail("Ignite 2 需要可绑定的标量字段。");
    const auto type=field.type.simplified().toUpper();
    if (type.contains("BINARY") && value.isValid() && !value.isNull() && value.metaType().id()!=QMetaType::QByteArray) {
        static const QRegularExpression hex(R"(\A(?:[A-Fa-f0-9]{2})*\z)");
        if (!hex.match(value.toString()).hasMatch()) fail("Ignite 2 二进制值需要十六进制字节。");
        value=QByteArray::fromHex(value.toString().toLatin1());
    }
    return "CAST("+marker+" AS "+type+")";
}

TableDefinition readIgnite2Table(Database& db, const CatalogNode& node, const Cancellation& cancel, bool details) {
    auto table=readJdbcTable(db,node,cancel,node.kind=="table",true);
    if (node.kind!="table") return table;
    const auto cache=cacheRecord(db,node,cancel);
    const auto id=cacheIdentity(node,cache);
    if (id.isEmpty() || (!node.key.isEmpty() && node.key!=id)) fail("Ignite 2 表与缓存身份发生变化，请重新读取。");
    table.node.key=id;
    table.node.tableProperties["ignite2CacheName"]=cache[1];
    table.node.tableProperties["ignite2Affinity"]=cache[4];
    table.node.tableProperties["ignite2Atomicity"]=cache[5];
    table.node.tableProperties["ignite2DataRegion"]=cache[6];
    table.node.tableProperties["ignite2CacheMode"]=cache[7];
    table.node.tableProperties["ignite2Backups"]=cache[8];
    table.detailsLoaded=details;
    if (keyNames(table).isEmpty()) fail("Ignite 2 JDBC 未返回完整主键。");
    const auto values=metadata(db,"SELECT COLUMN_NAME,DEFAULT_VALUE FROM SYS.TABLE_COLUMNS WHERE SCHEMA_NAME=? AND TABLE_NAME=?",
        {node.schema,node.object},cancel);
    QMap<QString,QVariant> defaults;
    for (const auto& row:values.rows) if (row.size()>=2) defaults.insert(row[0].toString(),row[1]);
    for (auto& field:table.columns) {
        if (!defaults.contains(field.name)) {
            field.protectedReason="此字段由 Ignite 2 缓存映射管理。";
            continue;
        }
        try {
            field.defaultExpression=nativeDefault(defaults.value(field.name),field);
        } catch (const std::exception& error) {
            field.protectedReason=QString::fromUtf8(error.what());
        }
    }
    if (!details) return table;
    const auto indexes=metadata(db,"SELECT INDEX_NAME,INDEX_TYPE,COLUMNS,IS_PK,IS_UNIQUE,INLINE_SIZE "
        "FROM SYS.INDEXES WHERE SCHEMA_NAME=? AND TABLE_NAME=? ORDER BY INDEX_NAME",
        {node.schema,node.object},cancel);
    for (const auto& row:indexes.rows) {
        if (row.size()<6 || row[0].toString().isEmpty()) fail("Ignite 2 索引目录返回不完整。");
        if (row[3].toBool()) continue;
        TableObject index;
        index.name=index.originalName=row[0].toString();
        index.method=row[1].toString();
        index.expression=row[2].toString();
        index.unique=row[4].toBool();
        if (index.unique || index.method!="SORTED" || index.name=="AFFINITY_KEY")
            index.protectedReason="系统、代理和非 B 树索引由 Ignite 2 管理。";
        else if (!row[5].isNull() && row[5].toInt()>=0) index.sqlMode=QString::number(row[5].toInt());
        table.objects<<index;
    }
    return table;
}

QString ignite2CreateTable(const TableDefinition& table) {
    QStringList fields;
    QSet<QString> known;
    for (const auto& field:table.columns) {
        if (known.contains(field.name)) fail("Ignite 2 字段名称不能重复。");
        known.insert(field.name);
        fields<<columnSql(field);
    }
    const auto key=keyNames(table);
    if (key.isEmpty()) fail("Ignite 2 表需要主键。");
    fields<<"PRIMARY KEY ("+formatIdentifierList(key,kind)+")";
    auto create="CREATE TABLE "+tableName(table.node)+" (\n    "+fields.join(",\n    ")+"\n)";
    const auto atomicity=table.node.tableProperties.value("ignite2Atomicity").toString();
    if (!atomicity.isEmpty()) {
        if (atomicity!="ATOMIC" && atomicity!="TRANSACTIONAL") fail("请选择 Ignite 2 原生缓存原子模式。");
        create+=" WITH \"ATOMICITY="+atomicity+"\"";
    }
    return create;
}

QString ignite2IndexSql(const CatalogNode& node, const TableObject& index) {
    if (index.kind!=TableObjectKind::Index || index.unique || index.constraint ||
        !index.predicate.isEmpty() || !index.comment.isEmpty() || !index.sql.isEmpty() ||
        (!index.method.isEmpty() && index.method!="SORTED"))
        fail("Ignite 2 对象编辑支持普通字段排序索引。");
    QString options;
    if (!index.sqlMode.isEmpty()) {
        bool valid=false;
        const auto inlineSize=index.sqlMode.toInt(&valid);
        if (!valid || inlineSize<0) fail("Ignite 2 索引 INLINE_SIZE 无效。");
        options=" INLINE_SIZE "+QString::number(inlineSize);
    }
    return "CREATE INDEX "+identifier(index.name)+" ON "+tableName(node)+" ("+indexTerms(index)+")"+options;
}

QStringList ignite2TableChanges(const TableDefinition& before,const TableDefinition& after) {
    if (isSystemCatalogNode(kind,after.node)) fail("Ignite 2 系统对象仅供查询。");
    if (!after.comment.isEmpty() || !after.tablespace.isEmpty() || !after.charset.isEmpty() ||
        !after.collation.isEmpty() || !after.rowFormat.isEmpty() || !after.engine.isEmpty())
        fail("请选择 Ignite 2 支持的表选项。");
    if (!before.exists) {
        if (!after.objects.isEmpty()) fail("请先创建 Ignite 2 表，再添加索引。");
        return {ignite2CreateTable(after)};
    }
    if (before.node.object!=after.node.object || before.node.schema!=after.node.schema ||
        keyNames(before)!=keyNames(after))
        fail("Ignite 2 不支持重命名表或修改已有主键。");
    const auto prefix="ALTER TABLE "+tableName(before.node)+" ";
    QStringList additions,drops,changes,kept,requested;
    QSet<QString> names,retained;
    for (const auto& field:after.columns) {
        if (names.contains(field.name)) fail("Ignite 2 字段名称不能重复。");
        names.insert(field.name);
        if (field.originalName.isEmpty()) {
            additions<<columnSql(field);
            continue;
        }
        if (!additions.isEmpty() || field.name!=field.originalName || retained.contains(field.name))
            fail("Ignite 2 新字段只能追加，已有字段不能移动或改名。");
        const auto original=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& item) {
            return item.name==field.originalName;
        });
        if (original==before.columns.cend() || *original!=field)
            fail("Ignite 2 已有字段类型、默认值及空值约束不能原位修改。");
        requested<<field.name;
        retained.insert(field.name);
    }
    for (const auto& field:before.columns) {
        if (retained.contains(field.name)) kept<<field.name;
        else if (!field.protectedReason.isEmpty() || field.primaryKey) fail("不能删除 Ignite 2 键或缓存映射字段。");
        else drops<<identifier(field.name);
    }
    if (kept!=requested) fail("Ignite 2 已有字段的顺序不能修改。");
    if (!additions.isEmpty()) changes<<prefix+"ADD COLUMN ("+additions.join(", ")+")";
    if (!drops.isEmpty()) changes<<prefix+"DROP COLUMN ("+drops.join(", ")+")";
    QStringList replacementSql;
    QSet<QString> indexNames;
    for (const auto& index:after.objects) {
        if (indexNames.contains(index.name)) fail("Ignite 2 索引名称不能重复。");
        indexNames.insert(index.name);
    }
    for (const auto& old:before.objects) {
        const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[&](const auto& item) {
            return item.originalName==old.name;
        });
        if (replacement==after.objects.cend()) {
            if (!old.protectedReason.isEmpty()) fail("不能删除 Ignite 2 系统索引。");
            changes<<"DROP INDEX "+identifier(before.node.schema)+"."+identifier(old.name);
        } else if (*replacement!=old) {
            if (!old.protectedReason.isEmpty()) fail("不能替换 Ignite 2 系统索引。");
            if (!replacementSql.isEmpty()) fail("请选择一个 Ignite 2 索引执行替换。");
            if (std::any_of(before.objects.cbegin(),before.objects.cend(),[&](const auto& index) {
                return index.name==replacement->name;
            })) fail("请为 Ignite 2 替代索引填写新的名称。");
            replacementSql<<ignite2IndexSql(after.node,*replacement)
                <<"DROP INDEX "+identifier(before.node.schema)+"."+identifier(old.name);
        }
    }
    for (const auto& index:after.objects) if (index.originalName.isEmpty()) changes<<ignite2IndexSql(after.node,index);
    if (changes.size()>1 || (!changes.isEmpty() && !replacementSql.isEmpty()))
        fail("Ignite 2 结构变更分别提交，请每次保存一项修改。");
    return replacementSql.isEmpty() ? changes : replacementSql;
}

QString ignite2ViewQuery(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto result=metadata(db,"SELECT \"SQL\" FROM SYS.VIEWS WHERE \"SCHEMA\"=? AND \"NAME\"=?",
        {node.schema,node.object},cancel);
    if (result.rows.size()!=1) fail("Ignite 2 目录中未找到当前视图。");
    return result.rows.front().value(0).toString();
}
}
