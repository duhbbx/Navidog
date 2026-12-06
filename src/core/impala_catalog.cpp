#include "navidog/impala_catalog.hpp"
#include "navidog/hive_catalog.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/source_design.hpp"
#include "navidog/sql.hpp"
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::Impala;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult query(Database& db,const QString& statement,const Cancellation& stop,int rows=10000) {
    auto result=db.execute(statement,{rows,24*1024*1024,1024*1024},stop);
    if (result.cancelled || stop->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Impala 目录超出完整读取范围。");
    return result;
}

QString scope(const ConnectionProfile& profile,const CatalogNode& node) {
    if (!node.database.isEmpty()) return node.database;
    if (!node.schema.isEmpty()) return node.schema;
    return profile.database.isEmpty() ? QString("default") : profile.database;
}

QString q(const QString& identifier) {
    if (identifier.isEmpty() || identifier.contains(QChar(0))) fail("Impala 对象标识不完整。");
    return quoteIdentifier(identifier,kind);
}

int column(const QueryResult& result,const QString& name) {
    for (int i=0;i<result.columns.size();++i)
        if (result.columns[i].compare(name,Qt::CaseInsensitive)==0) return i;
    return -1;
}

bool truth(const QVariant& value) {
    return QStringList{"true","1","yes"}.contains(value.toString().toLower());
}

CatalogNode child(const CatalogNode& parent,QString type,const QString& name) {
    CatalogNode result=parent;
    result.kind=std::move(type);
    result.name=name;
    result.key.clear();
    result.comment.clear();
    result.detail.clear();
    result.expandable=true;
    return result;
}

void parsedStorage(TableDefinition& table,const QueryResult& formatted) {
    QVariantMap& properties=table.node.tableProperties;
    QStringList partitions;
    enum class Section { Columns, Partitions, Details };
    auto section=Section::Columns;
    for (const auto& row:formatted.rows) {
        auto key=row.value(0).toString().trimmed().toLower();
        const auto value=row.value(1).toString().trimmed();
        if (key.startsWith("# partition information")) section=Section::Partitions;
        if (key.startsWith("# detailed table information") || key.startsWith("# storage information"))
            section=Section::Details;
        if (key.isEmpty() || key.startsWith('#') || value.isEmpty()) continue;
        if (section==Section::Partitions) partitions<<key;
        else if (section==Section::Details) {
            if (key.endsWith(':')) key.chop(1);
            properties[key]=value;
        }
    }
    properties["impalaPartitionColumns"]=partitions;
    table.node.detail=properties.value("table type",table.node.detail).toString();
    table.node.key=properties.value("kudu.table_id",properties.value("createtime",properties.value("create time"))).toString();
    table.comment=properties.value("comment",table.node.comment).toString();
    const auto type=properties.value("table_type").toString().toUpper();
    const auto format=properties.value("inputformat").toString().toUpper();
    if (type=="ICEBERG" || format.contains("ICEBERG") || properties.contains("iceberg.catalog") ||
        properties.value("storage_handler").toString().contains("iceberg",Qt::CaseInsensitive)) table.engine="ICEBERG";
    else if (properties.contains("kudu.table_name") || format.contains("KUDU")) table.engine="KUDU";
    else if (format.contains("PARQUET")) table.engine="PARQUET";
    else if (format.contains("ORC")) table.engine="ORC";
    else if (format.contains("TEXT")) table.engine="TEXTFILE";
    else if (format.contains("AVRO")) table.engine="AVRO";
}

QString signatureArguments(const QString& signature) {
    const auto open=signature.indexOf('(');
    if (open<1 || !signature.endsWith(')')) fail("Impala UDF 参数签名不完整。");
    const auto arguments=signature.mid(open+1,signature.size()-open-2).toUpper();
    static const QRegularExpression valid(R"(\A[A-Z0-9_ ,().*]*\z)");
    if (!valid.match(arguments).hasMatch() || (arguments.contains("..") && !arguments.endsWith("...")))
        fail("Impala UDF 参数签名含有未知语法。");
    return arguments;
}

QVector<CatalogNode> functions(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                const Cancellation& cancel) {
    QVector<CatalogNode> result;
    QHash<QString,int> java;
    for (const bool aggregate:{false,true}) {
        const auto rows=query(db,QString(aggregate?"SHOW AGGREGATE FUNCTIONS IN ":"SHOW FUNCTIONS IN ")+
            q(scope(profile,parent)),cancel);
        for (const auto& row:rows.rows) {
            const auto signature=row.value(1).toString();
            const auto opening=signature.indexOf('(');
            if (opening<=0) continue;
            const auto name=signature.left(opening).section('.',-1);
            const auto returnType=row.value(0).toString();
            const auto binary=row.value(2).toString();
            const bool signatureless=!aggregate && binary.compare("JAVA",Qt::CaseInsensitive)==0 && truth(row.value(3));
            const auto group=name.toCaseFolded();
            if (signatureless && java.contains(group)) {
                auto& item=result[java.value(group)];
                auto overloads=item.tableProperties.value("impalaOverloads").toStringList();
                overloads<<signature+" RETURNS "+returnType;
                item.tableProperties["impalaOverloads"]=overloads;
                continue;
            }
            auto item=child(parent,"function",signatureless ? name : signature);
            item.database=scope(profile,parent);
            item.object=name;
            item.detail=signature+" RETURNS "+returnType;
            item.key=signatureless ? QString("java") : signature;
            item.expandable=false;
            item.tableProperties["impalaAggregate"]=aggregate;
            item.tableProperties["impalaBinary"]=binary;
            item.tableProperties["impalaReturnType"]=returnType;
            item.tableProperties["impalaOverloads"]=QStringList{item.detail};
            if (signatureless) java[group]=int(result.size());
            result<<std::move(item);
        }
    }
    return result;
}
}

QString impalaQualifiedName(const ConnectionProfile& profile,const CatalogNode& node) {
    const auto database=q(scope(profile,node));
    if (node.kind=="database" || node.kind=="schema") return database;
    return database+'.'+q(node.object);
}

QString impalaDefinitionText(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                             const Cancellation& cancel) {
    const auto statement=(node.kind=="view" ? "SHOW CREATE VIEW " : "SHOW CREATE TABLE ")+impalaQualifiedName(profile,node);
    QStringList lines;
    for (const auto& row:query(db,statement,cancel).rows) lines<<row.value(0).toString();
    const auto ddl=lines.join('\n').trimmed();
    if (!ddl.startsWith("CREATE",Qt::CaseInsensitive)) fail("Impala 未返回完整 CREATE 定义。");
    return ddl;
}

TableDefinition readImpalaTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.exists=true;
    table.node=node;
    table.node.database=scope(profile,node);
    const auto name=impalaQualifiedName(profile,table.node);
    const auto fields=query(db,"DESCRIBE "+name,cancel);
    const auto primary=column(fields,"primary_key");
    const auto nullable=column(fields,"nullable");
    const auto defaults=column(fields,"default_value");
    int key=0;
    for (const auto& row:fields.rows) {
        const auto label=row.value(0).toString().trimmed();
        const auto type=row.value(1).toString().trimmed();
        if (label.isEmpty() || type.isEmpty() || label.startsWith('#')) continue;
        TableColumn field;
        field.name=field.originalName=label;
        field.type=type;
        field.comment=row.value(2).toString();
        field.nullable=nullable<0 || truth(row.value(nullable));
        field.defaultExpression=row.value(defaults).toString();
        if (primary>=0 && truth(row.value(primary))) field.primaryKey=++key;
        if (std::none_of(table.columns.cbegin(),table.columns.cend(),[&](const auto& item){return item.name==label;}))
            table.columns<<std::move(field);
    }
    if (table.columns.isEmpty()) fail("Impala 未返回表字段。");
    parsedStorage(table,query(db,"DESCRIBE FORMATTED "+name,cancel));
    if (primary>=0) {
        table.engine="KUDU";
        table.primaryKeyName="PRIMARY";
    }
    if (table.engine=="ICEBERG") {
        if (!table.node.tableProperties.contains("format-version")) {
            table.rawSql=impalaDefinitionText(db,profile,table.node,cancel);
            static const QRegularExpression property(R"('format-version'\s*=\s*'([0-9]+)')",QRegularExpression::CaseInsensitiveOption);
            const auto value=property.match(table.rawSql).captured(1);
            if (!value.isEmpty()) table.node.tableProperties["format-version"]=value;
        }
        const auto version=table.node.tableProperties.value("format-version").toString();
        const auto location=table.node.tableProperties.value("location").toString();
        const auto identifier=table.node.tableProperties.value("iceberg.table_identifier").toString();
        if (!table.node.key.isEmpty() && !location.isEmpty())
            table.node.key+='|'+location+'|'+identifier;
        table.node.tableProperties["impalaIcebergV2"]=version=="2";
    }
    if (!node.key.isEmpty() && node.kind=="table" && table.node.key!=node.key)
        fail("Impala 表身份已变化，请刷新目录。");
    if (details && table.rawSql.isEmpty()) table.rawSql=impalaDefinitionText(db,profile,table.node,cancel);
    table.detailsLoaded=details;
    return table;
}

CatalogResult loadImpalaCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                                const Cancellation& cancel) {
    CatalogResult result;
    try {
        const auto database=scope(profile,parent);
        if (parent.kind.isEmpty() || parent.kind=="connection") {
            for (const auto& row:query(db,"SHOW DATABASES",cancel).rows) {
                const auto name=row.value(0).toString();
                if (name.isEmpty()) continue;
                auto item=child(parent,"database",name);
                item.database=name;
                item.schema.clear();
                item.object.clear();
                item.comment=row.value(1).toString();
                result.nodes<<std::move(item);
            }
        } else if (parent.kind=="database" || parent.kind=="schema") {
            result.nodes<<child(parent,"tables","表")<<child(parent,"views","视图")<<child(parent,"functions","函数");
        } else if (parent.kind=="tables" || parent.kind=="views") {
            const auto tables=db.jdbcMetadata(JdbcMetadata::Tables,database,{}, {10000,24*1024*1024,65536},cancel);
            if (!tables.error.isEmpty() || tables.truncated || tables.cancelled || tables.cellTruncated)
                fail("Impala JDBC 关系目录读取不完整。"+tables.error);
            const auto schema=column(tables,"TABLE_SCHEM");
            const auto name=column(tables,"TABLE_NAME");
            const auto type=column(tables,"TABLE_TYPE");
            const auto details=column(tables,"REMARKS");
            if (!tables.rows.isEmpty() && (schema<0 || name<0 || type<0)) fail("Impala 关系目录缺少标识。");
            for (const auto& row:tables.rows) {
                if (row.value(schema).toString().compare(database,Qt::CaseInsensitive)!=0) continue;
                const auto object=row.value(name).toString(), storage=row.value(type).toString();
                const bool view=storage.contains("VIEW",Qt::CaseInsensitive);
                if (object.isEmpty() || view!=(parent.kind=="views")) continue;
                auto item=child(parent,view ? "view" : "table",object);
                item.database=database;
                item.object=object;
                item.detail=storage;
                item.comment=row.value(details).toString();
                result.nodes<<std::move(item);
            }
        } else if (parent.kind=="functions") {
            result.nodes=functions(db,profile,parent,cancel);
        } else if (parent.kind=="table" || parent.kind=="view") {
            const auto table=readImpalaTable(db,profile,parent,cancel,false);
            auto fields=child(parent,"columns","字段");
            fields.tableProperties["impalaParentKind"]=parent.kind;
            result.nodes<<std::move(fields);
            if (table.engine=="KUDU") result.nodes<<child(parent,"indexes","主键");
            if (!table.node.tableProperties.value("impalaPartitionColumns").toStringList().isEmpty())
                result.nodes<<child(parent,"impalaPartitions","分区");
        } else if (parent.kind=="columns" || parent.kind=="indexes") {
            auto table=parent;
            table.kind=parent.tableProperties.value("impalaParentKind","table").toString();
            const auto definition=readImpalaTable(db,profile,table,cancel,false);
            if (parent.kind=="indexes" && definition.engine=="KUDU") {
                auto item=child(parent,"primaryKey","PRIMARY");
                item.expandable=false;
                result.nodes<<std::move(item);
            }
            if (parent.kind=="columns") {
                for (const auto& field:definition.columns) {
                    auto item=child(parent,"column",field.name);
                    item.detail=field.type;
                    item.comment=field.comment;
                    item.expandable=false;
                    result.nodes<<std::move(item);
                }
            }
        } else if (parent.kind=="impalaPartitions") {
            const auto table=readImpalaTable(db,profile,parent,cancel,false);
            const auto fields=table.node.tableProperties.value("impalaPartitionColumns").toStringList();
            const auto partitions=query(db,"SHOW PARTITIONS "+impalaQualifiedName(profile,parent),cancel);
            for (const auto& row:partitions.rows) {
                if (row.value(0).toString()=="Total") continue;
                QVariantMap values;
                QStringList display;
                for (const auto& field:fields) {
                    const auto position=column(partitions,field);
                    if (position<0) continue;
                    values[field]=row.value(position);
                    display<<field+'='+row.value(position).toString();
                }
                if (values.size()!=fields.size() || fields.isEmpty()) continue;
                auto item=child(parent,"impalaPartition",display.join('/'));
                item.expandable=false;
                item.tableProperties["impalaPartitionValues"]=values;
                result.nodes<<std::move(item);
            }
        }
    } catch (const std::exception& e) {
        result.nodes.clear();
        result.cancelled=cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(e.what());
    }
    return result;
}

SourceDefinition readImpalaSource(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                  const Cancellation& cancel) {
    SourceDefinition source;
    source.node=node;
    source.exists=true;
    if (node.kind!="function") {
        source.sql=impalaDefinitionText(db,profile,node,cancel);
        return source;
    }
    auto parent=node;
    parent.kind="functions";
    const auto list=functions(db,profile,parent,cancel);
    QVector<CatalogNode> possible;
    for (const auto& entry:list)
        if (entry.object.compare(node.object,Qt::CaseInsensitive)==0 &&
            (node.key.isEmpty() || QString(entry.key).remove(QRegularExpression("\\s+")).compare(QString(node.key).remove(QRegularExpression("\\s+")),Qt::CaseInsensitive)==0) &&
            (node.key.isEmpty() || entry.tableProperties.value("impalaAggregate").toBool()==node.tableProperties.value("impalaAggregate").toBool()))
            possible<<entry;
    if (possible.size()!=1) fail("请选择有唯一签名的 Impala 函数。");
    source.node=possible.front();
    const auto command=QString(source.node.tableProperties.value("impalaAggregate").toBool() ?
        "SHOW CREATE AGGREGATE FUNCTION " : "SHOW CREATE FUNCTION ")+impalaQualifiedName(profile,source.node);
    try {
        const auto rows=query(db,command,cancel,1000);
        for (const auto& row:rows.rows) {
            const auto definition=row.value(0).toString().trimmed();
            const auto bytes=definition.toUtf8();
            const auto tokens=sql::lex({bytes.constData(),std::size_t(bytes.size())},sql::Dialect::SparkSql).tokens;
            const auto word=[&](const auto& token) {
                return QString::fromUtf8(bytes.constData()+token.begin,token.end-token.begin);
            };
            const auto function=std::find_if(tokens.cbegin(),tokens.cend(),[&](const auto& token) {
                return token.kind==sql::TokenKind::Word && word(token).compare("FUNCTION",Qt::CaseInsensitive)==0;
            });
            if (function==tokens.cend() || !definition.startsWith("CREATE",Qt::CaseInsensitive)) continue;
            auto cursor=function+1;
            for (;cursor!=tokens.cend();++cursor) {
                const auto text=word(*cursor).toUpper();
                if (text=="(" || text=="LOCATION" || text=="RETURNS") break;
            }
            if (cursor==tokens.cend()) continue;
            if (source.node.key=="java" && word(*cursor).compare("LOCATION",Qt::CaseInsensitive)==0) {
                source.sql=definition;
                return source;
            }
            if (source.node.key=="java" || word(*cursor)!="(") continue;
            const auto begin=cursor->end;
            int depth=1;
            for (++cursor;cursor!=tokens.cend();++cursor) {
                if (word(*cursor)=="(") ++depth;
                if (word(*cursor)==")" && --depth==0) break;
            }
            if (cursor==tokens.cend()) continue;
            auto actual=QString::fromUtf8(bytes.constData()+begin,cursor->begin-begin);
            actual.remove(QRegularExpression("\\s+"));
            auto expected=signatureArguments(source.node.key);
            expected.remove(QRegularExpression("\\s+"));
            if (actual.compare(expected,Qt::CaseInsensitive)==0) {
                source.sql=definition;
                return source;
            }
        }
    } catch (const std::exception&) {
        if (cancel->load()) throw;
    }
    source.creationContext["readOnlyDefinition"]=true;
    source.creationContext["readOnlyReason"]="Impala 函数目录未提供原始库路径和符号。";
    QStringList lines;
    for (const auto& overload:source.node.tableProperties.value("impalaOverloads").toStringList())
        lines<<"-- "+overload;
    source.sql=lines.join('\n');
    return source;
}

CatalogNode impalaFunctionIdentity(CatalogNode node,const QString& statement) {
    const auto bytes=statement.toUtf8();
    const auto tokens=sql::lex({bytes.constData(),std::size_t(bytes.size())},sql::Dialect::SparkSql).tokens;
    const auto word=[&](const auto& token) {
        return QString::fromUtf8(bytes.constData()+token.begin,token.end-token.begin);
    };
    const auto function=std::find_if(tokens.cbegin(),tokens.cend(),[&](const auto& token) {
        return token.kind==sql::TokenKind::Word && word(token).compare("FUNCTION",Qt::CaseInsensitive)==0;
    });
    if (function==tokens.cend()) fail("请输入完整的 Impala CREATE FUNCTION 定义。");
    const bool aggregate=function!=tokens.cbegin() && word(*(function-1)).compare("AGGREGATE",Qt::CaseInsensitive)==0;
    node.tableProperties["impalaAggregate"]=aggregate;
    auto opening=function+1;
    for (;opening!=tokens.cend();++opening) {
        const auto type=word(*opening).toUpper();
        if (type=="(" || type=="LOCATION") break;
    }
    if (opening==tokens.cend()) fail("Impala 函数定义缺少签名或库位置。");
    if (word(*opening)!="(") {
        if (aggregate) fail("Impala 聚合函数需要明确的参数签名。");
        node.key="java";
        node.tableProperties["impalaBinary"]="JAVA";
        return node;
    }
    const auto begin=opening->end;
    int depth=1;
    auto closing=opening+1;
    for (;closing!=tokens.cend();++closing) {
        if (word(*closing)=="(") ++depth;
        if (word(*closing)==")" && --depth==0) break;
    }
    if (closing==tokens.cend()) fail("Impala 函数参数括号不完整。");
    auto signature=QString::fromUtf8(bytes.constData()+begin,closing->begin-begin);
    signature.remove(QRegularExpression("\\s+"));
    node.key=node.object+'('+signature.toUpper()+')';
    signatureArguments(node.key);
    return node;
}

QString impalaFunctionDropSql(const ConnectionProfile& profile,const CatalogNode& node) {
    if (node.key.isEmpty()) fail("删除 Impala 函数需要准确签名。");
    const auto name=impalaQualifiedName(profile,node);
    if (node.key=="java") {
        if (node.tableProperties.value("impalaBinary").toString()!="JAVA") fail("无法确认无签名 Java 函数。");
        return "DROP FUNCTION "+name;
    }
    const auto args=signatureArguments(node.key);
    if (node.key.section('(',0,0).compare(node.object,Qt::CaseInsensitive)!=0)
        fail("Impala 函数签名和对象名称不一致。");
    return QString(node.tableProperties.value("impalaAggregate").toBool() ? "DROP AGGREGATE FUNCTION " : "DROP FUNCTION ")+
        name+'('+args+')';
}
MetadataSnapshot collectImpalaMetadata(Database& db,const ConnectionProfile& profile,
                                       const Cancellation& cancel,bool definitions) {
    MetadataSnapshot snapshot;
    snapshot.profileId=profile.id;
    snapshot.identity=metadataIdentity(profile);
    snapshot.driver=profile.driver;
    snapshot.serverVersion=db.serverVersion();
    snapshot.database=scope(profile,{});
    snapshot.key=metadataKey(profile,snapshot.database,{});
    snapshot.definitionsRead=snapshot.definitionsComplete=definitions;
    snapshot.tablesComplete=snapshot.columnsComplete=snapshot.routinesComplete=snapshot.commentsComplete=true;
    snapshot.commentsRead=true;
    CatalogNode database;
    database.kind="database";
    database.database=database.name=snapshot.database;
    const auto add=[&](const CatalogNode& entry)->MetadataObject& {
        if (snapshot.objects.size()>=20000) fail("Impala 目录已达搜索上限。");
        MetadataObject item;
        item.kind=entry.kind;
        item.database=entry.database;
        item.name=entry.object.isEmpty() ? entry.name : entry.object;
        item.type=entry.kind=="function"
            ? (entry.tableProperties.value("impalaAggregate").toBool() ? "aggregate:" : "scalar:")+entry.key : entry.detail;
        item.comments=entry.comment;
        item.key=metadataObjectFingerprint(entry.kind,entry.database,item.name+'|'+entry.key);
        snapshot.objects<<std::move(item);
        return snapshot.objects.last();
    };
    add(database);
    for (const auto& folder:loadImpalaCatalog(db,profile,database,cancel).nodes) {
        try {
            const auto listing=loadImpalaCatalog(db,profile,folder,cancel);
            if (!listing.error.isEmpty() || listing.cancelled || listing.truncated) fail(listing.error);
            for (const auto& entry:listing.nodes) {
                auto& object=add(entry);
                if (entry.kind=="function") {
                    if (definitions) {
                        const auto source=readImpalaSource(db,profile,entry,cancel);
                        if (source.creationContext.value("readOnlyDefinition").toBool()) snapshot.definitionsComplete=false;
                        else object.definition=source.sql;
                    }
                    continue;
                }
                const auto table=readImpalaTable(db,profile,entry,cancel,false);
                object.comments=table.comment;
                int order=0;
                for (const auto& field:table.columns) {
                    MetadataColumn info;
                    info.name=field.name;
                    info.type=field.type;
                    info.comments=field.comment;
                    info.ordinal=++order;
                    object.columns<<std::move(info);
                    if (field.primaryKey) object.primaryKey<<field.name;
                }
            }
        } catch (const std::exception& e) {
            if (cancel->load()) throw;
            if (snapshot.objectWarning.isEmpty()) snapshot.objectWarning=QString::fromUtf8(e.what());
            if (folder.kind=="functions") snapshot.routinesComplete=snapshot.definitionsComplete=false;
            else snapshot.tablesComplete=snapshot.columnsComplete=snapshot.commentsComplete=false;
        }
    }
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    return snapshot;
}

QString exportImpalaDatabase(const ConnectionProfile& profile,const CatalogNode& node,const QString& destination,
                              const TaskContext& task) {
    try {
        if (profile.driver!=kind || node.kind!="database" || destination.isEmpty())
            fail("请选择 Impala 数据库和导出路径。");
        auto target=profile;
        target.database=scope(profile,node);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        const auto name=q(target.database);
        QSaveFile output(destination);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto write=[&](QString sql) {
            if (task.cancel->load()) fail("操作已停止。");
            sql=sql.trimmed();
            if (!sql.endsWith(';')) sql+=';';
            const auto bytes=(sql+"\n\n").toUtf8();
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        };
        write("CREATE DATABASE IF NOT EXISTS "+name+
            (node.comment.isEmpty() ? QString{} : " COMMENT "+hiveSqlLiteral(node.comment)));
        write("USE "+name);
        QMap<QString,QString> views;
        qint64 completed=0;
        for (const auto& type:QStringList{"functions","tables","views"}) {
            auto folder=node;
            folder.kind=type;
            const auto items=loadImpalaCatalog(*db,target,folder,task.cancel);
            if (!items.error.isEmpty() || items.truncated || items.cancelled) fail("Impala 导出目录不完整。"+items.error);
            for (const auto& item:items.nodes) {
                if (type=="functions") {
                    const auto source=readImpalaSource(*db,target,item,task.cancel);
                    if (source.creationContext.value("readOnlyDefinition").toBool())
                        fail("Impala 未返回可还原的函数定义："+item.name);
                    write(source.sql);
                } else {
                    const auto ddl=impalaDefinitionText(*db,target,item,task.cancel);
                    if (type=="views") views.insert(item.object,ddl);
                    else write(ddl);
                }
                if (task.report) task.report({++completed,0,TaskUnit::Items,"正在导出 Impala 数据库"});
            }
        }
        const QRegularExpression relation(
            R"(\b(?:FROM|JOIN)\s+((?:`[^`]+`|[A-Za-z0-9_]+)\s*\.\s*)?(`[^`]+`|[A-Za-z0-9_]+))",
            QRegularExpression::CaseInsensitiveOption);
        while (!views.isEmpty()) {
            QStringList ready;
            for (auto it=views.cbegin();it!=views.cend();++it) {
                bool blocked=false;
                auto matches=relation.globalMatch(it.value());
                while (matches.hasNext()) {
                    const auto match=matches.next();
                    auto database=match.captured(1).trimmed();
                    if (database.endsWith('.')) database.chop(1);
                    database=database.remove('`').trimmed();
                    if (!database.isEmpty() && database.compare(target.database,Qt::CaseInsensitive)!=0) continue;
                    const auto dependency=match.captured(2).remove('`');
                    if (dependency.compare(it.key(),Qt::CaseInsensitive)!=0 && views.contains(dependency)) {
                        blocked=true;
                        break;
                    }
                }
                if (!blocked) ready<<it.key();
            }
            if (ready.isEmpty()) fail("无法确定 Impala 视图的安全创建顺序。");
            for (const auto& view:ready) write(views.take(view));
        }
        if (task.cancel->load()) fail("导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

}
