#include "navidog/inceptor_catalog.hpp"
#include "navidog/hive_catalog.hpp"
#include <QRegularExpression>
#include <QMap>
#include <algorithm>
#include <stdexcept>

namespace navidog {
namespace {
using K=DatabaseKind;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult query(Database& db,const QString& sql,const Cancellation& cancel, int maximum=10000) {
    auto result=db.execute(sql,{maximum,24*1024*1024,1024*1024},cancel);
    if (result.cancelled || cancel->load()) fail("Inceptor 目录操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Inceptor 目录超过完整读取范围。");
    return result;
}

CatalogNode child(const CatalogNode& parent,const QString& kind,const QString& name) {
    auto result=parent;
    result.kind=kind;
    result.name=name;
    result.detail.clear();
    result.comment.clear();
    result.key.clear();
    result.expandable=true;
    result.tableProperties.clear();
    return result;
}
int indexColumn(const QueryResult& result,const QString& label) {
    for (int index=0;index<result.columns.size();++index)
        if (result.columns[index].compare(label,Qt::CaseInsensitive)==0) return index;
    return -1;
}

void readGlobalIndexes(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto rows=db.jdbcMetadata(JdbcMetadata::Indexes,table.node.schema,table.node.object,
        {10000,8*1024*1024,2048},cancel);
    if (rows.cancelled || cancel->load()) fail("索引目录读取已停止。");
    if (!rows.error.isEmpty() || rows.truncated || rows.cellTruncated) {
        table.node.tableProperties["inceptorIndexCatalogNotice"]=rows.error.isEmpty() ? "索引目录超出读取范围" : rows.error;
        return;
    }
    const auto index=indexColumn(rows,"INDEX_NAME");
    const auto field=indexColumn(rows,"COLUMN_NAME");
    const auto position=indexColumn(rows,"ORDINAL_POSITION");
    const auto indexType=indexColumn(rows,"INDEX_TYPE");
    const auto segment=indexColumn(rows,"SEGMENT_LENGTH");
    QMap<QString,QMap<int,QPair<QString,int>>> fields;
    QMap<QString,QString> types;
    for (const auto& row:rows.rows) {
        const auto name=row.value(index).toString();
        const auto column=row.value(field).toString();
        const auto order=row.value(position).toInt();
        if (name.isEmpty() || column.isEmpty() || order<1) continue;
        if (name.compare(table.primaryKeyName,Qt::CaseInsensitive)==0) continue;
        fields[name].insert(order,{column,row.value(segment).toInt()});
        types[name]=row.value(indexType).toString();
    }
    for (auto it=fields.cbegin();it!=fields.cend();++it) {
        TableObject object;
        object.kind=TableObjectKind::Index;
        object.name=object.originalName=it.key();
        object.method=types.value(it.key()).toUpper();
        QStringList expressions;
        for (const auto& [column,length]:it.value()) {
            object.columns<<column;
            expressions<<quoteIdentifier(column,K::Inceptor)+(length>0 ? '('+QString::number(length)+')' : QString{});
        }
        object.expression=expressions.join(", ");
        if (object.method!="GLOBAL")
            object.protectedReason="驱动没有返回此索引的全局索引类型，请在原生 SQL 中核对定义。";
        table.objects<<std::move(object);
    }
}
}

QString inceptorSchema(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto schema=!node.schema.isEmpty() ? node.schema :
        !node.database.isEmpty() ? node.database : profile.database.isEmpty() ? QString("default") : profile.database;
    if (schema.contains(QChar(0))) fail("Inceptor 数据库名称无效。");
    return schema;
}

QString inceptorQualifiedName(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto schema=quoteIdentifier(inceptorSchema(profile,node),K::Inceptor);
    if (node.kind=="schema" || node.kind=="database") return schema;
    if (node.object.isEmpty() || node.object.contains(QChar(0))) fail("Inceptor 对象名称不完整。");
    return schema+'.'+quoteIdentifier(node.object,K::Inceptor);
}

QString inceptorSqlLiteral(QString value) {
    return hiveSqlLiteral(std::move(value));
}

TableDefinition readInceptorTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                  const Cancellation& cancel,bool details) {
    auto target=node;
    target.schema=target.database=inceptorSchema(profile,node);
    auto scoped=profile;
    scoped.database=target.database;
    auto table=readHiveTable(db,scoped,target,cancel,details);
    if (target.kind=="table") {
        const auto properties=query(db,"SHOW TBLPROPERTIES "+inceptorQualifiedName(scoped,target),cancel,5000);
        for (const auto& row:properties.rows) {
            const auto key=row.value(0).toString().trimmed().toLower();
            if (!key.isEmpty()) table.node.tableProperties[key]=row.value(1);
        }
        static const QRegularExpression storage(R"(\bSTORED\s+AS\s+(ORC_TRANSACTION|TORC|ORC|PARQUET|TEXTFILE|CSV|HOLODESK|HYPERDRIVE|HYPERBASE|ESDRIVE|SEARCH|SEQUENCEFILE|RCFILE)\b)",
            QRegularExpression::CaseInsensitiveOption);
        const auto ddl=details ? table.rawSql : hiveDefinitionText(db,scoped,target,cancel);
        const auto match=storage.match(ddl);
        if (match.hasMatch()) {
            const auto format=match.captured(1).toUpper();
            table.engine=format=="ORC_TRANSACTION" ? QString("TORC") : format;
        } else {
            const auto handler=table.node.tableProperties.value("storage handler").toString()+" "+ddl;
            if (handler.contains("HyperDrive",Qt::CaseInsensitive)) table.engine="HYPERDRIVE";
            else if (handler.contains("HBaseStorageHandler",Qt::CaseInsensitive)) table.engine="HYPERBASE";
        }
        if (details && QStringList{"HYPERBASE","HYPERDRIVE"}.contains(table.engine))
            readGlobalIndexes(db,table,cancel);
    }
    return table;
}

bool inceptorTransactionalTable(const TableDefinition& table) {
    if (table.node.kind!="table" || table.node.detail.compare("MANAGED_TABLE",Qt::CaseInsensitive)!=0)
        return false;
    return table.engine=="TORC" || (table.engine=="ORC" &&
        table.node.tableProperties.value("transactional").toString().compare("true",Qt::CaseInsensitive)==0 &&
        table.node.tableProperties.value("transactional_properties","default").toString().compare("default",Qt::CaseInsensitive)==0);
}

CatalogResult loadInceptorCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                  const Cancellation& cancel) {
    CatalogResult result;
    try {
        const auto schema=inceptorSchema(profile,parent);
        auto scope=parent;
        if (parent.kind!="connection") scope.database=scope.schema=schema;
        if (parent.kind=="schema") {
            result.nodes<<child(scope,"tables","表")<<child(scope,"views","视图")
                <<child(scope,"materializedViews","物化视图")<<child(scope,"functions","函数")<<child(scope,"procedures","存储过程");
        } else if (parent.kind=="materializedViews") {
            for (const auto& row:query(db,"SHOW MATERIALIZED VIEWS",cancel).rows) {
                const auto name=row.value(0).toString();
                if (name.isEmpty()) continue;
                auto view=child(scope,"materializedView",name);
                view.object=name;
                result.nodes<<std::move(view);
            }
        } else if (parent.kind=="indexes") {
            auto relation=scope;
            relation.kind="table";
            const auto definition=readInceptorTable(db,profile,relation,cancel,true);
            if (!definition.primaryKeyName.isEmpty()) {
                auto key=child(scope,"primaryKey",definition.primaryKeyName);
                key.expandable=false;
                result.nodes<<std::move(key);
            }
            for (const auto& index:definition.objects) {
                if (index.kind!=TableObjectKind::Index) continue;
                auto entry=child(scope,"index",index.name);
                entry.detail=index.method;
                entry.expandable=false;
                result.nodes<<std::move(entry);
            }
        } else if (QStringList{"tables","views","table","view","materializedView","columns",
                               "foreignKeys","hivePartitions"}.contains(parent.kind)) {
            result=loadHiveObjectCatalog(db,profile,scope,cancel);
            if (parent.kind=="table")
                result.nodes.erase(std::remove_if(result.nodes.begin(),result.nodes.end(),[](const auto& node) {
                    return node.kind=="checks";
                }),result.nodes.end());
        }
        for (auto& node:result.nodes) node.database=node.schema;
    } catch (const std::exception& error) {
        if (!cancel->load()) result.error=QString::fromUtf8(error.what());
    }
    result.cancelled|=cancel->load();
    return result;
}

}
