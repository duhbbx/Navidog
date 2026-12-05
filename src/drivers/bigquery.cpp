#include "navidog/catalog.hpp"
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
    if (value.isObject()) text = QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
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
    int connectMs_, queryMs_;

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

    void run(const QString &sql, const QVector<QVariant> &bindings, Collector &out, const Cancellation &cancel) {
        Job job{"navidog_" + QUuid::createUuid().toString(QUuid::Id128),region_};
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
                const auto page = request("GET",option(target,"pageToken",pageToken),{},deadline,cancel);
                if (!page.value("jobComplete").toBool()) {
                    QThread::msleep(30);
                    continue;
                }
                complete = true;
                if (fields.isEmpty()) {
                    fields = page.value("schema").toObject().value("fields").toArray();
                    if (fields.size() > 4096) fail("BigQuery 结果列数超出限制");
                    for (const auto &entry : fields) {
                        out.result.columns << entry.toObject().value("name").toString().left(512);
                        out.result.columnTypes << entry.toObject().value("type").toString().left(128);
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
        queryMs_((profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30)*1000) {
        if (!profile.password.isEmpty()) headers_ << qMakePair(QByteArray("Authorization"), "Bearer " + profile.password.toUtf8());
        request("GET",projectPath()+"/datasets?maxResults=1",{},QDeadlineTimer(connectMs_),cancellation());
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return "BigQuery REST v2"; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult execute(const QString &sql,QueryLimits limits,const Cancellation &cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString &sql,const QVector<QVariant> &bindings,QueryLimits limits,const Cancellation &cancel) override {
        Collector out(limits);
        try {
            native::validate(sql,sql::Dialect::GoogleSql);
            run(sql,bindings,out,cancel);
        } catch (const Cancelled &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        out.result.cancelled |= cancel->load();
        return std::move(out.result);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        const auto add = [&](const QString &kind, const QString &name, const QString &detail = {},
                             bool expandable = true, const QString &comment = {}) {
            if (name.isEmpty()) return;
            auto node = parent;
            node.kind = kind;
            node.name = name;
            node.detail = detail;
            node.comment = comment;
            node.expandable = expandable;
            if (kind == "schema") node.schema = name;
            if (kind == "table" || kind == "view") node.object = name;
            out.nodes << std::move(node);
        };
        try {
            const auto datasets = projectPath()+"/datasets";
            if (parent.kind == "connection") {
                directory(datasets+"?maxResults=200","datasets",out,cancel,[&](const QJsonObject &item) {
                    add("schema",item.value("datasetReference").toObject().value("datasetId").toString(),
                        item.value("location").toString(), true, item.value("description").toString());
                });
            } else if (parent.kind == "schema") {
                add("tables","表");
                add("views","视图");
            } else if (parent.kind == "tables" || parent.kind == "views") {
                const auto path = datasets+'/'+segment(parent.schema)+"/tables?maxResults=200";
                directory(path,"tables",out,cancel,[&](const QJsonObject &item) {
                    const auto type = item.value("type").toString();
                    const bool view = type == "VIEW" || type == "MATERIALIZED_VIEW";
                    if (view == (parent.kind == "views")) {
                        add(view ? "view" : "table", item.value("tableReference").toObject().value("tableId").toString(),
                            type, true, item.value("description").toString());
                    }
                });
            } else if (parent.kind == "table" || parent.kind == "view") {
                add("columns","字段");
            } else if (parent.kind == "columns") {
                const auto path = datasets+'/'+segment(parent.schema)+"/tables/"+segment(parent.object);
                const auto table = request("GET",path,{},QDeadlineTimer(queryMs_),cancel);
                for (const auto &entry : table.value("schema").toObject().value("fields").toArray()) {
                    if (out.nodes.size() >= 2000) {
                        out.truncated = true;
                        break;
                    }
                    const auto field = entry.toObject();
                    auto type = field.value("type").toString();
                    if (field.value("mode").toString() == "REPEATED") type = "ARRAY<"+type+">";
                    add("column", field.value("name").toString(), type, false, field.value("description").toString());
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
