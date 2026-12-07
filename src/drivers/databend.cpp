#include "quesail/database.hpp"
#include "collector.hpp"
#include "http_json.hpp"
#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopeGuard>

namespace quesail {
namespace {
using native::fail;
constexpr int maxPages = 4096;
constexpr int resourceTimeoutMs = 3500;

QByteArray queryEndpoint(const QString &uri, const QString &id) {
    const auto base = QString("/v1/query/") + id;
    if (uri != base && !uri.startsWith(base + '/'))
        fail("Databend 返回了不属于本查询的路径");
    static const QRegularExpression safe(R"(^/v1/query/[A-Za-z0-9_-]+(?:/(?:page/[0-9]+|kill|final))?$)");
    if (!safe.match(uri).hasMatch()) fail("Databend 响应中的查询路径无效");
    return uri.toLatin1();
}

class DatabendDatabase final : public Database {
    native::HttpJsonTransport http_;
    QByteArray authorization_, warehouse_, routeHint_, sessionHeader_;
    QJsonObject session_;
    QString version_;
    int timeoutMs_;

    native::HttpResponse send(const QByteArray &verb, const QByteArray &endpoint, const QJsonObject &body,
                              const Cancellation &cancel, int timeout) {
        native::HttpHeaders headers{{"Content-Type","application/json"},{"Authorization",authorization_}};
        if (!warehouse_.isEmpty()) headers << qMakePair(QByteArray("X-DATABEND-WAREHOUSE"),warehouse_);
        if (!routeHint_.isEmpty()) headers << qMakePair(QByteArray("X-DATABEND-ROUTE-HINT"),routeHint_);
        if (!sessionHeader_.isEmpty()) headers << qMakePair(QByteArray("X-DATABEND-SESSION"),sessionHeader_);
        const auto response = http_.request(verb,endpoint,
            body.isEmpty() ? QByteArray{} : QJsonDocument(body).toJson(QJsonDocument::Compact),headers,cancel,timeout);
        if (response.status >= 200 && response.status < 300 && !response.cancelled) {
            const auto route = response.header("X-DATABEND-ROUTE-HINT");
            if (!route.isEmpty()) routeHint_ = route;
            const auto session = response.header("X-DATABEND-SESSION");
            if (!session.isEmpty()) sessionHeader_ = session;
        }
        return response;
    }

    QJsonObject page(const QByteArray &verb, const QByteArray &endpoint, const QJsonObject &body,
                     const Cancellation &cancel, QDeadlineTimer &deadline) {
        if (deadline.hasExpired()) fail("Databend 查询超时");
        const auto response = send(verb,endpoint,body,cancel,int(deadline.remainingTime()));
        if (response.cancelled) return {};
        const auto json = QJsonDocument::fromJson(response.body);
        if (response.status < 200 || response.status >= 300)
            fail(QString("Databend 查询接口返回 HTTP %1").arg(response.status));
        if (!json.isObject()) fail("Databend 查询接口未返回有效 JSON");
        const auto result = json.object();
        if (result.value("session").isObject()) session_ = result.value("session").toObject();
        return result;
    }

    void release(const QByteArray &path) {
        if (path.isEmpty()) return;
        try { send("GET",path,{},cancellation(),resourceTimeoutMs); } catch (const std::exception &) {}
    }

    static QVariant cell(const QJsonValue &value, native::Collector &collector) {
        if (value.isNull() || value.isUndefined()) return {};
        if (value.isDouble() || value.isBool()) return value.toVariant();
        auto text = value.isArray() ? QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact) :
                    value.isObject() ? QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact) :
                    value.toString().toUtf8();
        if (text.size() > collector.limits.maxCellBytes) {
            text.truncate(collector.limits.maxCellBytes);
            collector.result.cellTruncated = true;
        }
        return QString::fromUtf8(text);
    }

    QueryResult run(const QString &sql, QueryLimits limits, const Cancellation &cancel, int timeout) {
        native::validate(sql,sql::Dialect::Databend);
        native::Collector collector(limits);
        auto &out = collector.result;
        if (cancel->load()) { out.cancelled = true; return out; }
        QByteArray final, kill;
        bool completed = false, released = false;
        const auto cleanup = qScopeGuard([&] {
            if (!released) {
                if (!completed) release(kill);
                release(final);
            }
        });
        try {
            const int perPage = qMin(1000,limits.maxRows + 1);
            QDeadlineTimer deadline(timeout);
            // The first response obtains a query ID before waiting for result pages.
            const QJsonObject query{{"sql",sql},{"session",session_},
                {"pagination",QJsonObject{{"wait_time_secs",0},{"max_rows_per_page",perPage},
                                          {"max_rows_in_buffer",qMax(perPage,100)}}}};
            auto current = page("POST","/v1/query",query,cancel,deadline);
            const auto id = current.value("id").toString();
            if (!id.isEmpty()) {
                if (const auto uri = current.value("kill_uri").toString(); !uri.isEmpty()) kill = queryEndpoint(uri,id);
                if (const auto uri = current.value("final_uri").toString(); !uri.isEmpty()) final = queryEndpoint(uri,id);
            }
            for (int number = 0; !cancel->load() && number < maxPages; ++number) {
                const auto error = current.value("error").toObject();
                const auto state = current.value("state").toString();
                completed = state == "Succeeded" || state == "Failed";
                if (!error.isEmpty() || state == "Failed")
                    fail(error.value("message").toString("Databend 查询失败").left(1000));
                if (id.isEmpty()) fail("Databend 未返回查询 ID");
                if (current.value("id").toString(id) != id) fail("Databend 返回了其他查询的结果");
                const auto schema = current.value("schema").toArray();
                if (schema.size() > 4096) fail("Databend 查询列数超过上限");
                if (out.columns.isEmpty()) {
                    for (const auto &entry : schema) {
                        const auto column = entry.toObject();
                        out.columns << column.value("name").toString();
                        out.columnTypes << column.value("type").toString();
                    }
                }
                const auto written = current.value("stats").toObject().value("write_progress").toObject().value("rows");
                if (!written.isUndefined()) out.affectedRows = written.toVariant().toLongLong();
                for (const auto &entry : current.value("data").toArray()) {
                    if (cancel->load()) break;
                    const auto fields = entry.toArray();
                    if (fields.size() != out.columns.size()) fail("Databend 结果列数与元数据不一致");
                    QVector<QVariant> row;
                    row.reserve(fields.size());
                    for (const auto &field : fields) row << cell(field,collector);
                    if (!collector.add(std::move(row))) break;
                }
                if (preview_ && !out.rows.isEmpty()) preview_(out);
                if (out.truncated || cancel->load()) break;
                const auto next = current.value("next_uri").toString();
                if (next.isEmpty()) break;
                if (number + 1 == maxPages) { out.truncated = true; break; }
                const auto path = queryEndpoint(next,id);
                current = page("GET",path,{},cancel,deadline);
                if (path == final) released = true;
            }
        } catch (const std::exception &error) {
            if (!cancel->load()) out.error = QString::fromUtf8(error.what());
        }
        out.cancelled = cancel->load();
        return out;
    }

public:
    explicit DatabendDatabase(const ConnectionProfile &profile)
        : http_(profile), authorization_(native::HttpJsonTransport::basicAuth(profile.user,profile.password)),
          warehouse_(profile.databendWarehouse.toUtf8()),
          session_{{"database",profile.database.isEmpty() ? QString("default") : profile.database}},
          timeoutMs_(1000 * qBound(1,profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 45,600)) {
        const auto initial = run("SELECT version()",{1,32768,4096},cancellation(),profile.advanced.connectTimeout * 1000);
        if (!initial.error.isEmpty()) fail(initial.error);
        version_ = initial.rows.value(0).value(0).toString();
        if (!version_.contains("databend",Qt::CaseInsensitive)) fail("该端点未返回 Databend 服务版本");
    }
    ~DatabendDatabase() override { authorization_.fill('\0'); sessionHeader_.fill('\0'); }
    QStringList tables() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QString serverVersion() override { return version_; }
    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return run(sql,limits,cancel,timeoutMs_);
    }
};
}

std::unique_ptr<Database> connectDatabend(const ConnectionProfile &profile) {
    return std::make_unique<DatabendDatabase>(profile);
}
}
