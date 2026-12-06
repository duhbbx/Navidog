#include "navidog/transwarp_catalog.hpp"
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
    if (result.cancelled || cancel->load()) fail("目录操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("目录超过完整读取范围。");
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

void readArgoIndexes(Database& db,TableDefinition& table,const Cancellation& cancel) {
    const auto rows=db.execute("SELECT HOLO_INDEX ("+transwarpSqlLiteral(table.node.schema)+", "+
        transwarpSqlLiteral(table.node.object)+")",{10000,8*1024*1024,8192},cancel);
    if (rows.cancelled || cancel->load()) fail("索引目录读取已停止。");
    const auto column=indexColumn(rows,"column_name");
    const auto relation=indexColumn(rows,"table_name");
    const auto schema=indexColumn(rows,"database_name");
    const auto type=indexColumn(rows,"index_type");
    const bool incomplete=rows.truncated || rows.cellTruncated ||
        (!rows.rows.isEmpty() && (column<0 || relation<0 || schema<0 || type<0));
    if (!rows.error.isEmpty() || incomplete) {
        table.node.tableProperties["argoIndexCatalogNotice"]=rows.error.isEmpty() ? "索引目录未完整返回。" : rows.error;
        return;
    }
    for (const auto& row:rows.rows) {
        if (row.value(schema).toString().compare(table.node.schema,Qt::CaseInsensitive)!=0 ||
            row.value(relation).toString().compare(table.node.object,Qt::CaseInsensitive)!=0) continue;
        const auto kind=row.value(type).toString().toUpper();
        const auto name=row.value(column).toString();
        const auto field=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& candidate) {
            return candidate.name.compare(name,Qt::CaseInsensitive)==0;
        });
        if (field==table.columns.cend()) continue;
        TableObject index;
        index.kind=TableObjectKind::Index;
        index.name=index.originalName=field->name;
        index.expression=quoteIdentifier(field->name,K::ArgoDb);
        index.columns= QStringList{field->name};
        if (kind=="GLOBAL" && argoRowKey(table).isEmpty()) index.method="FINE-GRAINED";
        else {
            index.method=kind;
            index.protectedReason="此索引由 ArgoDB 存储提供方维护。";
        }
        table.objects<<std::move(index);
    }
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

QVector<CatalogNode> argoViews(Database& db,const ConnectionProfile& profile,CatalogNode folder,
                              bool materialized,const Cancellation& cancel) {
    folder.kind="views";
    auto result=loadHiveObjectCatalog(db,profile,folder,cancel);
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cancelled) fail("ArgoDB 视图目录未完整返回。");
    const auto parameters=db.execute("SELECT table_name,parameter_value FROM system.table_parameters_v "
        "WHERE LOWER(database_name)=LOWER("+transwarpSqlLiteral(folder.schema)+") AND "
        "LOWER(parameter_key)='materialized_table'",{10000,16*1024*1024,8192},cancel);
    const bool bulk=parameters.error.isEmpty() && !parameters.cancelled && !parameters.truncated &&
        !parameters.cellTruncated;
    QMap<QString,QString> materializedTables;
    if (bulk)
        for (const auto& row:parameters.rows)
            materializedTables[row.value(0).toString().toCaseFolded()]=row.value(1).toString().trimmed();
    QVector<CatalogNode> views;
    for (auto& node:result.nodes) {
        auto backing=materializedTables.value(node.object.toCaseFolded());
        if (!bulk) {
            const auto rows=query(db,"DESCRIBE FORMATTED "+transwarpQualifiedName(profile,node),cancel,5000);
            for (const auto& row:rows.rows) {
                const auto name=row.value(0).toString().trimmed().toLower();
                if (name=="materialized_table" || name=="materialized_table:") {
                    backing=row.value(1).toString().trimmed();
                    break;
                }
            }
        }
        const bool isMaterialized=!backing.isEmpty() && backing.compare("NULL",Qt::CaseInsensitive)!=0;
        if (materialized!=isMaterialized) continue;
        if (isMaterialized) {
            node.kind="materializedView";
            node.detail="ArgoDB 2.0";
            node.tableProperties["argoMaterializedV2"]=true;
            node.tableProperties["argoMaterializedTable"]=backing;
        }
        views<<std::move(node);
    }
    return views;
}
}

QString transwarpSchema(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto schema=!node.schema.isEmpty() ? node.schema :
        !node.database.isEmpty() ? node.database : profile.database.isEmpty() ? QString("default") : profile.database;
    if (schema.contains(QChar(0))) fail("数据库名称无效。");
    return schema;
}

QString transwarpQualifiedName(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto schema=quoteIdentifier(transwarpSchema(profile,node),profile.driver);
    if (node.kind=="schema" || node.kind=="database") return schema;
    if (node.object.isEmpty() || node.object.contains(QChar(0))) fail("对象名称不完整。");
    return schema+'.'+quoteIdentifier(node.object,profile.driver);
}

QString transwarpSqlLiteral(QString value) {
    return hiveSqlLiteral(std::move(value));
}

TableDefinition readTranswarpTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                  const Cancellation& cancel,bool details) {
    auto target=node;
    target.schema=target.database=transwarpSchema(profile,node);
    const auto storedId=target.key.startsWith("argo:") ? target.key : QString{};
    if (!storedId.isEmpty()) target.key.clear();
    auto scoped=profile;
    scoped.database=target.database;
    auto table=readHiveTable(db,scoped,target,cancel,details);
    if (target.kind=="table") {
        if (profile.driver==K::ArgoDb) {
            const auto identity=db.execute("SELECT table_id FROM system.tables_v WHERE LOWER(database_name)=LOWER("+
                transwarpSqlLiteral(target.schema)+") AND LOWER(table_name)=LOWER("+transwarpSqlLiteral(target.object)+")",
                {2,8192,1024},cancel);
            if (identity.cancelled || cancel->load()) fail("表目录读取已停止。");
            bool valid=false;
            const auto id=identity.rows.value(0).value(0).toLongLong(&valid);
            if (identity.error.isEmpty() && !identity.truncated && !identity.cellTruncated &&
                identity.rows.size()==1 && valid && id>0)
                table.node.key="argo:"+QString::number(id);
            if (!storedId.isEmpty() && table.node.key!=storedId)
                fail("ArgoDB 表身份已变化或无法确认，请刷新目录。");
        }
        const auto properties=query(db,"SHOW TBLPROPERTIES "+transwarpQualifiedName(scoped,target),cancel,5000);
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
        if (profile.driver==K::ArgoDb && table.engine=="HOLODESK") {
            const auto key=argoRowKey(table);
            if (table.primaryKeyName.isEmpty() && !key.isEmpty()) {
                for (auto& column:table.columns) {
                    const auto position=key.indexOf(column.name);
                    if (position>=0) {
                        column.primaryKey=position+1;
                        column.nullable=false;
                    }
                }
            }
            if (details) readArgoIndexes(db,table,cancel);
        } else if (details && QStringList{"HYPERBASE","HYPERDRIVE"}.contains(table.engine))
            readGlobalIndexes(db,table,cancel);
    }
    return table;
}

QStringList argoRowKey(const TableDefinition& table) {
    const auto raw=table.node.tableProperties.value("holodesk.rowkey").toString();
    if (raw.trimmed().isEmpty()) return {};
    QStringList fields;
    for (const auto& name:raw.split(',')) {
        const auto field=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& column) {
            return column.name.compare(name.trimmed(),Qt::CaseInsensitive)==0;
        });
        if (field==table.columns.cend() || fields.contains(field->name)) fail("Holodesk Rowkey 与字段目录不一致。");
        fields<<field->name;
    }
    return fields;
}

bool argoInsertRejectsDuplicates(const TableDefinition& table) {
    return argoRowKey(table).isEmpty() ||
        table.node.tableProperties.value("holodesk.rowkey.strategy").toString().compare("conflict",Qt::CaseInsensitive)==0;
}

QString transwarpTransactionType(K driver,const TableDefinition& table) {
    if (table.node.kind!="table" || table.node.detail.compare("MANAGED_TABLE",Qt::CaseInsensitive)!=0)
        return {};
    if (driver==K::ArgoDb && table.engine=="HOLODESK") return "holodesk";
    if (table.engine=="TORC" || (table.engine=="ORC" &&
        table.node.tableProperties.value("transactional").toString().compare("true",Qt::CaseInsensitive)==0 &&
        table.node.tableProperties.value("transactional_properties","default").toString().compare("default",Qt::CaseInsensitive)==0))
        return "inceptor";
    return {};
}

CatalogResult loadTranswarpCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                  const Cancellation& cancel) {
    CatalogResult result;
    try {
        const auto schema=transwarpSchema(profile,parent);
        auto scope=parent;
        if (parent.kind!="connection") scope.database=scope.schema=schema;
        if (parent.kind=="schema") {
            result.nodes<<child(scope,"tables","表")<<child(scope,"views","视图")
                <<child(scope,"materializedViews","物化视图")<<child(scope,"functions","函数")<<child(scope,"procedures","存储过程");
        } else if (parent.kind=="materializedViews") {
            if (profile.driver==K::ArgoDb) result.nodes=argoViews(db,profile,scope,true,cancel);
            const auto legacy=profile.driver==K::ArgoDb ?
                query(db,"SELECT table_name FROM system.materialized_views_v WHERE LOWER(database_name)=LOWER("+
                    transwarpSqlLiteral(schema)+")",cancel) :
                query(db,"SHOW MATERIALIZED VIEWS",cancel);
            for (const auto& row:legacy.rows) {
                const auto name=row.value(0).toString().trimmed();
                if (name.isEmpty()) continue;
                if (std::any_of(result.nodes.cbegin(),result.nodes.cend(),[&](const auto& entry) {
                    return entry.object.compare(name,Qt::CaseInsensitive)==0;
                })) continue;
                auto view=child(scope,"materializedView",name);
                view.object=name;
                result.nodes<<std::move(view);
            }
        } else if (parent.kind=="views" && profile.driver==K::ArgoDb) {
            result.nodes=argoViews(db,profile,scope,false,cancel);
        } else if (parent.kind=="indexes") {
            auto relation=scope;
            relation.kind="table";
            const auto definition=readTranswarpTable(db,profile,relation,cancel,true);
            if (!definition.primaryKeyName.isEmpty()) {
                auto key=child(scope,"primaryKey",definition.primaryKeyName);
                key.expandable=false;
                result.nodes<<std::move(key);
            } else if (profile.driver==K::ArgoDb && !argoRowKey(definition).isEmpty()) {
                auto key=child(scope,"primaryKey","Rowkey");
                key.expandable=false;
                key.tableProperties["argoRowKey"]=true;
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
