#include "navidog/bigquery.hpp"
#include <QDateTime>
#include <QHash>
#include "collector.hpp"
#include "http_json.hpp"

#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QUuid>

namespace navidog {
namespace {
using native::Collector;
using native::fail;

class Cancelled final {};

QByteArray segment(const QString &value) {
    return QUrl::toPercentEncoding(value);
}

QByteArray option(const QByteArray &path, const QString &name, const QString &value) {
    if (value.isEmpty()) return path;
    return path + (path.contains('?') ? '&' : '?') + name.toLatin1() + '=' + segment(value);
}

int waitTime(const QDeadlineTimer &deadline,const Cancellation &cancel) {
    if (cancel->load()) throw Cancelled{};
    if (deadline.hasExpired()) fail("BigQuery 请求超时");
    return int(deadline.remainingTime());
}

QString operationError(const QJsonObject &error) {
    auto message = error.value("message").toString().left(1000);
    if (message.isEmpty()) message = "服务端报告查询失败";
    return "BigQuery：" + message;
}

QJsonObject parameter(const QVariant &value) {
    QString type = "STRING";
    QJsonValue encoded;
    if (!value.isNull()) {
        switch (value.userType()) {
        case QMetaType::Bool:
            type = "BOOL";
            encoded = value.toBool() ? "true" : "false";
            break;
        case QMetaType::Int: case QMetaType::LongLong: case QMetaType::UInt:
            type = "INT64";
            encoded = value.toString();
            break;
        case QMetaType::Double: case QMetaType::Float:
            type = "FLOAT64";
            encoded = QString::number(value.toDouble(),'g',17);
            break;
        case QMetaType::QByteArray:
            type = "BYTES";
            encoded = QString::fromLatin1(value.toByteArray().toBase64());
            break;
        default:
            encoded = value.toString();
            break;
        }
    } else {
        encoded = QJsonValue::Null;
    }
    return {{"parameterType",QJsonObject{{"type",type}}},{"parameterValue",QJsonObject{{"value",encoded}}}};
}

QVariant resultCell(const QJsonValue &value, const QJsonObject &field, Collector &out) {
    if (value.isNull() || value.isUndefined()) return {};
    if (field.value("type").toString() == "BYTES" && field.value("mode").toString() != "REPEATED" && value.isString()) {
        auto bytes = QByteArray::fromBase64(value.toString().toLatin1());
        if (bytes.size() > out.limits.maxCellBytes) {
            bytes.truncate(out.limits.maxCellBytes);
            out.result.cellTruncated = true;
        }
        return bytes;
    }
    QString text;
    if (field.value("type").toString()=="TIMESTAMP" && field.value("mode").toString()!="REPEATED") {
        bool ok=false;
        const auto micros=value.toVariant().toLongLong(&ok);
        if (!ok) fail("BigQuery 返回了无效的时间戳");
        auto seconds=micros/1000000;
        auto fraction=micros%1000000;
        if (fraction<0) { --seconds; fraction+=1000000; }
        text=QDateTime::fromSecsSinceEpoch(seconds,Qt::UTC).toString("yyyy-MM-dd HH:mm:ss")+
             QString(".%1+00").arg(fraction,6,10,QChar('0'));
    } else if (value.isObject()) text = QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    else if (value.isArray()) text = QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    else text = value.toVariant().toString();

    const auto maxChars = qMax(1,out.limits.maxCellBytes/2);
    if (text.size() > maxChars) {
        text.truncate(maxChars);
        if (!text.isEmpty() && text.at(text.size() - 1).isHighSurrogate()) text.chop(1);
        out.result.cellTruncated = true;
    }
    return text;
}

struct Job {
    QString id, region;
};

class BigQueryDatabase final : public Database {
    native::HttpJsonTransport transport_;
    native::HttpHeaders headers_{{"Content-Type","application/json"}};
    QString project_, dataset_, region_, maxBilled_;
    QHash<QString,QString> datasetLocations_;
    int connectMs_;
    bool readOnly_;
    int queryMs_;

    QByteArray projectPath() const { return "/bigquery/v2/projects/" + segment(project_); }

    QJsonObject request(const QByteArray &method, const QByteArray &path, const QJsonObject &data,
                        const QDeadlineTimer &deadline, const Cancellation &cancel) {
        const auto payload = method == "POST" ? QJsonDocument(data).toJson(QJsonDocument::Compact) : QByteArray{};
        const auto response = transport_.request(method,path,payload,headers_,cancel,waitTime(deadline,cancel));
        if (response.cancelled) throw Cancelled{};
        if (response.status == 401) fail("BigQuery OAuth 访问令牌无效或已过期");
        if (response.status == 403) fail("BigQuery 拒绝请求，请检查项目权限或扫描限制");
        const auto document = QJsonDocument::fromJson(response.body);
        if (response.status < 200 || response.status >= 300) {
            const auto error = document.object().value("error").toObject();
            fail(error.isEmpty() ? QString("BigQuery 请求返回 HTTP %1").arg(response.status) : operationError(error));
        }
        if (!document.isObject()) fail("BigQuery 响应格式无效");
        return document.object();
    }

    void cancelJob(const Job &job) {
        try {
            auto path = projectPath()+"/jobs/"+segment(job.id)+"/cancel";
            request("POST",option(path,"location",job.region),{},QDeadlineTimer(1800),cancellation());
        } catch (...) {
            // The job may already have completed or the connection may be gone.
        }
    }

    QJsonObject getDataset(const QString& name,const Cancellation& cancel) {
        return request("GET",projectPath()+"/datasets/"+segment(name),{},QDeadlineTimer(queryMs_),cancel);
    }

    QString datasetLocation(const QString& name,const Cancellation& cancel) {
        auto found=datasetLocations_.constFind(name);
        if (found!=datasetLocations_.cend()) return *found;
        const auto location=getDataset(name,cancel).value("location").toString();
        if (location.isEmpty()) fail("BigQuery 未返回数据集位置");
        datasetLocations_.insert(name,location);
        return location;
    }

    void run(const QString &sql, const QVector<QVariant> &bindings, Collector &out, const Cancellation &cancel) {
        Job job{"navidog_" + QUuid::createUuid().toString(QUuid::Id128),
                dataset_.isEmpty() ? region_ : datasetLocation(dataset_,cancel)};
        const auto deadline = QDeadlineTimer(queryMs_);
        const auto jobs = projectPath()+"/jobs";
        QJsonObject reference{{"projectId",project_},{"jobId",job.id}};
        if (!job.region.isEmpty()) reference["location"] = job.region;
        QJsonObject query{{"query",sql},{"useLegacySql",false}};
        if (!dataset_.isEmpty()) query["defaultDataset"] = QJsonObject{{"projectId",project_},{"datasetId",dataset_}};
        if (!maxBilled_.isEmpty()) query["maximumBytesBilled"] = maxBilled_;
        if (!bindings.isEmpty()) {
            QJsonArray values;
            for (const auto &value : bindings) values.append(parameter(value));
            query["parameterMode"] = "POSITIONAL";
            query["queryParameters"] = values;
        }
        bool submitted = false, complete = false;
        try {
            waitTime(deadline,cancel);
            submitted = true;
            const auto created = request("POST",jobs,{{"jobReference",reference},{"configuration",QJsonObject{{"query",query}}}},deadline,cancel);
            const auto remoteRef = created.value("jobReference").toObject();
            if (!remoteRef.value("location").toString().isEmpty()) job.region = remoteRef.value("location").toString();
            const auto status = created.value("status").toObject().value("errorResult").toObject();
            if (!status.isEmpty()) fail(operationError(status));
            const auto base = option(projectPath()+"/queries/"+segment(job.id),"location",job.region);
            QSet<QString> pageTokens;
            QJsonArray fields;
            QString pageToken;
            do {
                const auto pageSize = QString::number(qBound(1,out.limits.maxRows-int(out.result.rows.size())+1,200));
                auto target = option(option(base,"timeoutMs","1000"),"maxResults",pageSize);
                target = option(target,"formatOptions.useInt64Timestamp","true");
                const auto page = request("GET",option(target,"pageToken",pageToken),{},deadline,cancel);
                if (!page.value("jobComplete").toBool()) {
                    QThread::msleep(30);
                    continue;
                }
                if (!complete) {
                    const auto status=request("GET",option(jobs+"/"+segment(job.id),"location",job.region),
                                          {},deadline,cancel).value("status").toObject().value("errorResult").toObject();
                    if (!status.isEmpty()) fail(operationError(status));
                }
                complete = true;
                if (fields.isEmpty()) {
                    fields = page.value("schema").toObject().value("fields").toArray();
                    if (fields.size() > 4096) fail("BigQuery 结果列数超出限制");
                    for (const auto &entry : fields) {
                        out.result.columns << entry.toObject().value("name").toString().left(512);
                        out.result.columnTypes << bigQueryFieldType(entry.toObject());
                    }
                }
                if (page.contains("numDmlAffectedRows"))
                    out.result.affectedRows = page.value("numDmlAffectedRows").toString().toLongLong();
                for (const auto &item : page.value("rows").toArray()) {
                    waitTime(deadline,cancel);
                    const auto values = item.toObject().value("f").toArray();
                    if (values.size() != fields.size()) fail("BigQuery 结果与字段数量不符");
                    QVector<QVariant> row;
                    row.reserve(values.size());
                    for (int i = 0; i < values.size(); ++i)
                        row << resultCell(values[i].toObject().value("v"),fields[i].toObject(),out);
                    if (!out.add(std::move(row))) return;
                }
                pageToken = page.value("pageToken").toString();
                if (!pageToken.isEmpty() && (pageTokens.contains(pageToken) || pageTokens.size() >= 1024))
                    fail("BigQuery 返回重复或过多的分页令牌");
                if (!pageToken.isEmpty()) pageTokens.insert(pageToken);
                if (!pageToken.isEmpty() && out.result.rows.size() >= out.limits.maxRows) {
                    out.result.truncated = true;
                    return;
                }
            } while (!complete || !pageToken.isEmpty());
        } catch (...) {
            if (submitted && !complete && (cancel->load() || deadline.hasExpired())) cancelJob(job);
            if (submitted && bigQueryTransactionScript(sql)) {
                out.result.executionUnknown=true;
                try {
                    const auto path=option(jobs+"/"+segment(job.id),"location",job.region);
                    const auto status=request("GET",path,{},QDeadlineTimer(1800),cancellation()).value("status").toObject();
                    if (status.value("state")=="DONE" && status.value("errorResult").isObject())
                        out.result.executionUnknown=false;
                } catch (const std::exception&) {
                    // The status may be unavailable after an interrupted submission.
                }
            }
            throw;
        }
    }

    template<typename Callback>
    void directory(const QByteArray &path,const QString &field,CatalogResult &out,const Cancellation &cancel,
                   const Callback &add) {
        QDeadlineTimer deadline(queryMs_);
        QSet<QString> tokens;
        QString cursor;
        do {
            const auto page = request("GET",option(path,"pageToken",cursor),{},deadline,cancel);
            for (const auto &item : page.value(field).toArray()) {
                waitTime(deadline,cancel);
                if (out.nodes.size() >= 2000) {
                    out.truncated = true;
                    return;
                }
                add(item.toObject());
            }
            cursor = page.value("nextPageToken").toString();
            if (!cursor.isEmpty() && (tokens.contains(cursor) || tokens.size() >= 32)) {
                out.truncated = true;
                return;
            }
            if (!cursor.isEmpty()) tokens.insert(cursor);
        } while (!cursor.isEmpty());
    }

public:
    explicit BigQueryDatabase(const ConnectionProfile &profile):transport_(profile),
        project_(profile.database.section('.',0,0)),dataset_(profile.database.section('.',1,1)),
        region_(profile.bigQueryLocation),maxBilled_(profile.bigQueryMaxBilled),
        connectMs_(profile.advanced.connectTimeout*1000),
        readOnly_(profile.readOnly),
        queryMs_((profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30)*1000) {
        if (!profile.password.isEmpty()) headers_ << qMakePair(QByteArray("Authorization"), "Bearer " + profile.password.toUtf8());
        request("GET",projectPath()+"/datasets?maxResults=1",{},QDeadlineTimer(connectMs_),cancellation());
    }

    void setQuerySchema(const QString& schema,const Cancellation& cancel) override {
        if (!schema.isEmpty()) {
            bigQueryDatasetName(project_,schema);
            datasetLocation(schema,cancel);
        }
        dataset_=schema;
    }

    QStringList tables() override {
        if (dataset_.isEmpty()) return {};
        CatalogNode parent;
        parent.kind="tables";
        parent.schema=dataset_;
        const auto result=nativeCatalog(parent,cancellation());
        if (!result.error.isEmpty()) fail(result.error);
        QStringList names;
        for (const auto& node : result.nodes) names<<node.object;
        return names;
    }
    QString serverVersion() override { return "BigQuery REST v2"; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult execute(const QString &sql,QueryLimits limits,const Cancellation &cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString &sql,const QVector<QVariant> &bindings,QueryLimits limits,const Cancellation &cancel) override {
        Collector out(limits);
        bool completed=false;
        try {
            if (readOnly_ && !bigQueryReadOnlySql(sql)) fail("BigQuery 只读连接仅允许查询。");
            if (!(definitionMode_ && bigQueryTransactionScript(sql)))
                native::validate(sql,sql::Dialect::GoogleSql,definitionMode_);
            run(sql,bindings,out,cancel);
            completed=true;
        } catch (const Cancelled &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        if (!completed) out.result.cancelled |= cancel->load();
        return std::move(out.result);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        const auto add = [&](const QString &kind, const QString &name, const QString &detail = {},
                             bool expandable = true, const QString &comment = {}) {
            if (name.isEmpty()) return;
            auto node = parent;
            node.kind = kind;
            node.database = project_;
            node.name = name;
            node.detail = detail;
            node.comment = comment;
            node.expandable = expandable;
            if (kind == "schema") node.schema = name;
            if (kind == "table" || kind == "view" || kind=="materializedView") node.object = name;
            out.nodes << std::move(node);
        };
        try {
            const auto datasets = projectPath()+"/datasets";
            const auto tablePath=datasets+'/'+segment(parent.schema)+"/tables";
            if (parent.kind == "connection") {
                directory(datasets+"?maxResults=200","datasets",out,cancel,[&](const QJsonObject &item) {
                    const auto name=item.value("datasetReference").toObject().value("datasetId").toString();
                    const auto location=item.value("location").toString();
                    if (!name.isEmpty() && !location.isEmpty()) datasetLocations_.insert(name,location);
                    add("schema",name,location,true,item.value("description").toString());
                });
            } else if (parent.kind == "schema") {
                add("tables","表");
                add("views","视图");
                add("materializedViews","物化视图");
                add("functions","函数");
                add("procedures","存储过程");
            } else if (parent.kind == "tables" || parent.kind == "views" || parent.kind=="materializedViews") {
                directory(tablePath+"?maxResults=200","tables",out,cancel,[&](const QJsonObject &item) {
                    const auto type = item.value("type").toString();
                    const QString kind=type=="VIEW" ? "view" : type=="MATERIALIZED_VIEW" ? "materializedView" : "table";
                    if (kind+"s" == parent.kind) {
                        const auto name=item.value("tableReference").toObject().value("tableId").toString();
                        if (!name.isEmpty()) {
                            add(kind,name,type,true,item.value("description").toString());
                            out.nodes.back().key=item.value("creationTime").toVariant().toString();
                        }
                    }
                });
            } else if (parent.kind == "table" || parent.kind == "view" || parent.kind=="materializedView") {
                add("columns","字段");
                if (parent.kind=="table" && parent.detail=="TABLE") {
                    add("primaryKeys","主键");
                    add("foreignKeys","外键");
                    add("indexes","索引");
                }
            } else if (parent.kind=="bigQueryDatasetDetails") {
                const auto data=getDataset(parent.schema,cancel);
                add("schema",parent.schema,data.value("location").toString(),true,data.value("description").toString());
                out.nodes.back().tableProperties=data.toVariantMap();
            } else if (QStringList{"columns","primaryKeys","foreignKeys","bigQueryTableDetails"}.contains(parent.kind)) {
                const auto table = request("GET",tablePath+'/'+segment(parent.object),{},QDeadlineTimer(queryMs_),cancel);
                if (parent.kind=="bigQueryTableDetails") {
                    const auto type=table.value("type").toString();
                    add(type=="VIEW" ? "view" : type=="MATERIALIZED_VIEW" ? "materializedView" : "table",
                        parent.object,type,true,table.value("description").toString());
                    out.nodes.back().tableProperties=table.toVariantMap();
                    out.nodes.back().key=table.value("creationTime").toVariant().toString();
                } else if (parent.kind=="columns") {
                    for (const auto &entry : table.value("schema").toObject().value("fields").toArray()) {
                        if (out.nodes.size() >= 2000) { out.truncated = true; break; }
                        const auto field=entry.toObject();
                        add("column",field.value("name").toString(),bigQueryFieldType(field),false,
                            field.value("description").toString());
                    }
                } else {
                    const auto constraints=table.value("tableConstraints").toObject();
                    if (parent.kind=="primaryKeys") {
                        QStringList names;
                        for (const auto& value : constraints.value("primaryKey").toObject().value("columns").toArray())
                            names<<value.toString();
                        if (!names.isEmpty()) add("primaryKey","PRIMARY KEY",names.join(", "),false);
                    } else {
                        for (const auto& value : constraints.value("foreignKeys").toArray()) {
                            const auto foreign=value.toObject();
                            add("foreignKey",foreign.value("name").toString(),
                                foreign.value("referencedTable").toObject().value("tableId").toString(),false);
                        }
                    }
                }
            }
        } catch (const Cancelled &) {
            out.cancelled = true;
        } catch (const std::exception &error) {
            out.error = QString::fromUtf8(error.what());
        }
        return out;
    }
};
}

std::unique_ptr<Database> connectBigQuery(const ConnectionProfile &profile) {
    return std::make_unique<BigQueryDatabase>(profile);
}

}
