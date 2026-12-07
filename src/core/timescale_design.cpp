#include "quesail/timescale_design.hpp"
#include "quesail/database_tools.hpp"
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto engine = DatabaseKind::TimescaleDb;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString ident(const QString& value) {
    if (value.isEmpty() || value.toUtf8().size() > 63 || value.contains(QChar(0)))
        fail("TimescaleDB 对象名称无效。");
    return quoteIdentifier(value,engine);
}
QString relation(const CatalogNode& node) { return ident(node.schema) + '.' + ident(node.object); }
QString literal(QString value) {
    if (value.contains(QChar(0))) fail("TimescaleDB 表达式中包含空字符。");
    value.replace("\\","\\\\").replace("'","''");
    return "E'" + value + "'";
}
bool truth(const QVariant& value) { return QStringList{"1","true","t"}.contains(value.toString()); }

QueryResult read(Database& db, const QString& sql, const QVector<QVariant>& args, const Cancellation& cancel, int maxRows) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maxRows,8*1024*1024,1048576};
    const auto result = args.isEmpty() ? db.execute(sql,limits,cancel) : db.executeBound(sql,args,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("TimescaleDB 目录超过完整读取上限。");
    return result;
}
}

QString timescaleExtensionSchema(Database& db, const Cancellation& cancel, bool required) {
    const auto catalog = read(db,"SELECT n.nspname FROM pg_catalog.pg_extension e "
        "JOIN pg_catalog.pg_namespace n ON n.oid=e.extnamespace WHERE e.extname='timescaledb'",{},cancel,2);
    if (!required && catalog.rows.isEmpty()) return {};
    if (catalog.rows.size()!=1 || catalog.rows.front().value(0).toString().isEmpty())
        fail("当前数据库未提供 TimescaleDB 扩展目录。");
    return catalog.rows.front().value(0).toString();
}

TimescaleHypertable readTimescaleHypertable(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    TimescaleHypertable result;
    if (node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(engine,node)) return result;
    result.extensionSchema=timescaleExtensionSchema(db,cancel,false);
    if (result.extensionSchema.isEmpty()) return result;
    const auto table = read(db,"SELECT hypertable_name,hypertable_schema,num_dimensions,num_chunks,compression_enabled,"
        "pg_catalog.current_database() FROM timescaledb_information.hypertables "
        "WHERE hypertable_schema=$1 AND hypertable_name=$2",{node.schema,node.object},cancel,2);
    if (table.rows.isEmpty()) return result;
    const auto row=table.rows.front();
    if (table.rows.size()!=1 || row.value(0).toString()!=node.object || row.value(1).toString()!=node.schema ||
        (!node.database.isEmpty() && row.value(5).toString()!=node.database))
        fail("无法确认超表身份，请刷新目录。");
    result.exists=true;
    result.compressed=truth(row.value(4));
    result.chunks=row.value(3).toLongLong();
    const auto dimensions=read(db,"SELECT dimension_number,column_name,dimension_type,time_interval::text,"
        "integer_interval::text,num_partitions::text FROM timescaledb_information.dimensions "
        "WHERE hypertable_schema=$1 AND hypertable_name=$2 ORDER BY dimension_number",{node.schema,node.object},cancel,16);
    if (dimensions.rows.isEmpty() || dimensions.rows.size()!=row.value(2).toInt())
        fail("未能完整读取超表分区维度。");
    for (const auto& item:dimensions.rows) {
        const auto interval=item.value(3).toString();
        const auto integer=item.value(4).toString();
        result.dimensions << TimescaleDimension{item.value(1).toString(),interval.isEmpty()?integer:interval,
                                                !integer.isEmpty(),item.value(5).toInt()};
    }
    const auto functions=read(db,"SELECT d.column_name,d.partitioning_func_schema,d.partitioning_func,"
        "d.integer_now_func_schema,d.integer_now_func FROM _timescaledb_catalog.dimension d "
        "JOIN _timescaledb_catalog.hypertable h ON h.id=d.hypertable_id WHERE h.schema_name=$1 AND h.table_name=$2",
        {node.schema,node.object},cancel,16);
    if (functions.rows.size()!=result.dimensions.size()) fail("未能完整读取超表分区函数。");
    for (auto& dim:result.dimensions) {
        const auto info=std::find_if(functions.rows.cbegin(),functions.rows.cend(),
            [&](const auto& entry){return entry.value(0).toString()==dim.column;});
        if (info==functions.rows.cend()) fail("超表分区函数的字段已变化。");
        dim.customFunctionSchema=info->value(1).toString();
        dim.customFunction=info->value(2).toString();
        dim.nowSchema=info->value(3).toString();
        dim.nowFunction=info->value(4).toString();
    }
    const auto spaces=read(db,"SELECT s::text FROM " + ident(result.extensionSchema) +
        ".show_tablespaces(CAST($1 AS regclass)) AS s",{relation(node)},cancel,1024);
    for (const auto& space:spaces.rows) result.tablespaces << space.value(0).toString();
    return result;
}

QStringList timescalePartitionSql(const CatalogNode& target, const QVector<TimescaleDimension>& dimensions,
                                  const QString& extensionSchema) {
    if (dimensions.isEmpty() || dimensions.size()>16) fail("需要至少一个有效的时间分区维度。");
    const auto object=literal(relation(target))+"::regclass";
    const auto prefix=extensionSchema.isEmpty()?QString{}:ident(extensionSchema)+'.';
    static const QRegularExpression wholeNumber(R"(\A[0-9]{1,19}\z)");
    QSet<QString> previous;
    QStringList statements;
    for (int i=0;i<dimensions.size();++i) {
        const auto& dim=dimensions.at(i);
        if (dim.column.isEmpty() || previous.contains(dim.column) || dim.partitions<0 ||
            dim.partitions>32767 || (i==0 && dim.partitions>0))
            fail("超表时间或分区键无效。");
        previous.insert(dim.column);
        auto options = QString{};
        if (dim.partitions) options=", number_partitions => " + QString::number(dim.partitions);
        else if (!dim.interval.isEmpty()) {
            if (dim.numeric) {
                bool ok=false;
                const auto step=dim.interval.toLongLong(&ok);
                if (!wholeNumber.match(dim.interval).hasMatch() || !ok || step<=0)
                    fail("超表整数时间间隔必须为正整数。");
                options=", chunk_time_interval => " + QString::number(step) + "::bigint";
            } else {
                options=", chunk_time_interval => " + literal(dim.interval) + "::interval";
            }
        }
        if (!dim.customFunction.isEmpty()) {
            const auto function=ident(dim.customFunctionSchema)+'.'+ident(dim.customFunction);
            options+=QString(i==0 ? ", time_partitioning_func => " : ", partitioning_func => ") +
                literal(function)+"::regproc";
        }
        if (i==0) statements << "SELECT " + prefix + "create_hypertable(" + object + ", " +
            literal(dim.column) + "::name" + options + ", create_default_indexes => false)";
        else statements << "SELECT " + prefix + "add_dimension(" + object + ", " + literal(dim.column) + "::name" + options + ")";
        if (!dim.nowFunction.isEmpty())
            statements << "SELECT " + prefix + "set_integer_now_func(" + object + ", " +
                literal(ident(dim.nowSchema)+'.'+ident(dim.nowFunction)) + "::regproc)";
    }
    return statements;
}

QString timescaleNewHypertableSql(const TableDefinition& definition, const QString& extensionSchema) {
    const auto field=std::find_if(definition.columns.cbegin(),definition.columns.cend(),[&](const auto& column) {
        return column.name==definition.timescaleTimeColumn;
    });
    if (field==definition.columns.cend() || !field->generatedExpression.isEmpty())
        fail("请选择普通时间字段作为超表分区键。");
    const auto type=field->type.section('(',0,0).trimmed().toLower();
    const bool numeric=QStringList{"int2","int4","int8","smallint","integer","bigint","int"}.contains(type);
    if (!numeric && !QStringList{"date","timestamp","timestamptz","timestamp with time zone","timestamp without time zone"}.contains(type))
        fail("超表时间键需要 DATE、TIMESTAMP 或整数类型。");
    if (numeric && definition.timescaleChunkInterval.isEmpty()) fail("整数时间键需要明确的分块间隔。");
    if (!numeric && !definition.timescaleChunkInterval.isEmpty()) {
        static const QRegularExpression interval(R"(\A[1-9][0-9]{0,8} (?:seconds?|minutes?|hours?|days?|weeks?|months?|years?)\z)",
                                                 QRegularExpression::CaseInsensitiveOption);
        if (!interval.match(definition.timescaleChunkInterval).hasMatch())
            fail("时间间隔格式示例为 7 days 或 12 hours。");
    }
    if (field->nullable && !field->primaryKey) fail("超表的时间键必须设为非空。");
    const auto primary=std::any_of(definition.columns.cbegin(),definition.columns.cend(),
        [](const auto& column) { return column.primaryKey!=0; });
    if (primary && !field->primaryKey) fail("超表主键必须包含时间分区键。");
    return timescalePartitionSql(definition.node,{{field->name,definition.timescaleChunkInterval,numeric,0}},
                                 extensionSchema).front();
}

std::optional<SourceDefinition> readTimescaleContinuousAggregate(Database& db, const CatalogNode& node,
                                                                const Cancellation& cancel) {
    if (timescaleExtensionSchema(db,cancel,false).isEmpty()) return {};
    const auto match=read(db,"SELECT view_owner,view_definition,materialized_only,"
        "COALESCE((pg_catalog.to_jsonb(a)->>'finalized')::boolean,true),compression_enabled,"
        "hypertable_schema,hypertable_name,materialization_hypertable_schema,materialization_hypertable_name,"
        "pg_catalog.current_database(),c.oid::text FROM timescaledb_information.continuous_aggregates a "
        "JOIN pg_catalog.pg_namespace ns ON ns.nspname=a.view_schema "
        "JOIN pg_catalog.pg_class c ON c.relnamespace=ns.oid AND c.relname=a.view_name "
        "WHERE a.view_schema=$1 AND a.view_name=$2",{node.schema,node.object},cancel,2);
    if (match.rows.isEmpty()) return {};
    const auto row=match.rows.front();
    if (match.rows.size()!=1 || (!node.database.isEmpty() && row.value(9).toString()!=node.database) ||
        (!node.key.isEmpty() && row.value(10).toString()!=node.key))
        fail("无法确认连续聚合所属数据库。");
    auto query=row.value(1).toString().trimmed();
    if (query.endsWith(';')) query.chop(1);
    if (query.isEmpty()) fail("当前账号无法读取连续聚合查询定义。");
    SourceDefinition result;
    result.exists=true;
    result.node=node;
    result.node.kind="materializedView";
    result.node.key=row.value(10).toString();
    result.node.tableProperties["timescaleContinuous"]=true;
    result.creationContext={{"timescaleContinuous",true},{"timescaleMaterializedOnly",truth(row.value(2))},
        {"timescaleOwner",row.value(0).toString()},{"timescaleSource",row.value(5).toString()+'.'+row.value(6).toString()},
        {"timescaleSourceSchema",row.value(5).toString()},{"timescaleSourceName",row.value(6).toString()},
        {"timescaleMaterialization",row.value(7).toString()+'.'+row.value(8).toString()},
        {"readOnlyDefinition",true},{"readOnlyReason","连续聚合的查询定义可查看。实时聚合可在设置中调整。"}};
    const auto mode=truth(row.value(2))?QString("true"):QString("false");
    result.sql="CREATE MATERIALIZED VIEW " + relation(node) +
        " WITH (timescaledb.continuous, timescaledb.materialized_only = " + mode +
        (truth(row.value(3)) ? "" : ", timescaledb.finalized = false") +
        ") AS\n" + query + "\nWITH NO DATA;";
    return result;
}

QString timescaleContinuousTemplate(const CatalogNode& node) {
    auto target=node;
    if (target.schema.isEmpty()) target.schema="public";
    if (target.object.isEmpty()) target.object="new_continuous_aggregate";
    return "CREATE MATERIALIZED VIEW " + relation(target) +
        " WITH (timescaledb.continuous) AS\nSELECT time_bucket(INTERVAL '1 hour', time) AS bucket, count(*) AS samples\n"
        "FROM " + ident(target.schema) + ".measurements\nGROUP BY 1\nWITH NO DATA;";
}
}
