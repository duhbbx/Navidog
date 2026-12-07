#include "quesail/database.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "collector.hpp"
#include "sqlite_ssh_protocol.hpp"

namespace quesail {
namespace {
class SshSqliteDatabase final : public Database {
    std::unique_ptr<SshWorkerChannel> channel_;
    QString version_;
    int sequence_ = 0;
    int timeoutMs_;
    bool healthy_ = true;
    bool active_ = false;

    QJsonObject request(QJsonObject message,const Cancellation &cancel,int timeoutMs) {
        if (!healthy_) sqlite_worker::fail("SQLite SSH 会话已断开");
        if (sequence_ == std::numeric_limits<int>::max()) sequence_ = 0;
        const auto id = ++sequence_;
        message["id"]=id;
        const auto data=sqlite_worker::line(message);
        if (data.size()>sqlite_worker::maxRequestBytes)
            sqlite_worker::fail("SQLite SSH 请求超过上限");
        const auto stop=sqlite_worker::line({{"id",id},{"operation","cancel"}});
        QJsonObject response;
        try {
            response=sqlite_worker::parse(channel_->exchange(data,stop,cancel,timeoutMs));
            if (response.value("id").toInt()!=id) sqlite_worker::fail("SQLite SSH 响应与请求不匹配");
            active_=response.value("active").toBool();
        } catch (...) {
            healthy_=false;
            channel_.reset();
            if (cancel && cancel->load()) return {{"cancelled",true}};
            throw;
        }
        return response;
    }

public:
    explicit SshSqliteDatabase(const ConnectionProfile &profile)
        : channel_(openSshSqliteWorker(profile)),
          timeoutMs_(1000*qBound(1,profile.advanced.readTimeout>0?profile.advanced.readTimeout:60,600)) {
        const auto ready=request({{"operation","open"},{"path",profile.database},{"readOnly",profile.readOnly}},
                                 {},1000*profile.advanced.connectTimeout);
        const auto error=ready.value("error").toString();
        if (!error.isEmpty()) sqlite_worker::fail(error);
        version_=ready.value("version").toString();
        if (version_.isEmpty()) sqlite_worker::fail("远端 SQLite Worker 未返回版本");
    }

    bool healthy() const override { return healthy_; }
    QString serverVersion() override { return version_; }
    TransactionState transactionState() const override {
        return !healthy_ ? TransactionState::Unknown : active_ ? TransactionState::Active : TransactionState::Idle;
    }
    QStringList tables() override {
        const auto result=execute("SELECT name FROM sqlite_schema WHERE type IN ('table','view') ORDER BY name LIMIT 1000",
                                  {},cancellation());
        if (!result.error.isEmpty()) sqlite_worker::fail(result.error);
        QStringList names;
        for (const auto &row : result.rows) names << row.value(0).toString();
        return names;
    }
    QueryResult execute(const QString &sql,QueryLimits limits,const Cancellation &cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString &sql,const QVector<QVariant> &values,QueryLimits limits,
                             const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &result=collector.result;
        if (cancel->load()) { result.cancelled=true; return result; }
        native::validate(sql,sql::Dialect::SQLite,definitionMode_);
        QJsonArray parameters;
        for (const auto &value : values) parameters.append(sqlite_worker::encode(value));
        const auto reply=request({{"operation","query"},{"sql",sql},{"parameters",parameters},
                                  {"maxRows",limits.maxRows},{"maxCell",limits.maxCellBytes},
                                  {"maxBytes",qint32(qMin<qint64>(limits.maxBytes,sqlite_worker::maxResultBytes))}},
                                 cancel,timeoutMs_);
        result.cancelled=reply.value("cancelled").toBool() || cancel->load();
        result.error=reply.value("error").toString();
        if (result.cancelled || !result.error.isEmpty()) return result;
        const auto columns=reply.value("columns").toArray();
        const auto types=reply.value("types").toArray();
        if (columns.size()>sqlite_worker::maxColumnCount || columns.size()!=types.size())
            sqlite_worker::fail("SQLite SSH Worker 返回了无效的列");
        for (const auto &column : columns) result.columns << column.toString();
        for (const auto &type : types) result.columnTypes << type.toString();
        for (const auto &entry : reply.value("rows").toArray()) {
            const auto wire=entry.toArray();
            if (wire.size()!=columns.size()) sqlite_worker::fail("SQLite SSH Worker 返回了无效的行");
            QVector<QVariant> row;
            for (const auto &cell : wire) row << sqlite_worker::decode(cell);
            if (!collector.add(std::move(row))) break;
        }
        result.affectedRows=reply.value("changed").toString().toLongLong();
        result.cellTruncated=reply.value("cellTruncated").toBool();
        result.truncated|=reply.value("truncated").toBool();
        return result;
    }
};
}

std::unique_ptr<Database> connectSqliteSsh(const ConnectionProfile &profile) {
    return std::make_unique<SshSqliteDatabase>(profile);
}
}
