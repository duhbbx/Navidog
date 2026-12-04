#include "navidog/catalog.hpp"
#include "collector.hpp"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <limits>

namespace navidog {
namespace {
constexpr int maxRequestBytes = 4 * 1024 * 1024;
constexpr int maxReplyBytes = 8 * 1024 * 1024;
constexpr int maxResultBytes = 6 * 1024 * 1024;

struct Interrupted {};

QString workerPath() {
    auto directory = QCoreApplication::applicationDirPath();
    QString name = "navidog-nebula-worker";
#ifdef Q_OS_WIN
    name += ".exe";
#endif
#ifdef Q_OS_MACOS
    const auto bundled = directory + "/../Helpers/" + name;
    if (QFileInfo(bundled).isExecutable()) return bundled;
    if (directory.endsWith("/navidog.app/Contents/MacOS")) directory += "/../../..";
#endif
    const auto path = directory + '/' + name;
    return QFileInfo(path).isExecutable() ? path : QString{};
}

QVariant decodeCell(const QJsonValue &cell) {
    if (cell.isBool() || cell.isString() || cell.isNull()) return cell.toVariant();
    const auto tagged = cell.toObject();
    bool valid = false;
    if (tagged.contains("integer")) {
        const auto value = tagged.value("integer").toString().toLongLong(&valid);
        if (valid) return value;
    }
    if (tagged.contains("real")) {
        const auto text = tagged.value("real").toString();
        const auto value = text.toDouble(&valid);
        if (valid) return value;
        if (text == "NaN") return std::numeric_limits<double>::quiet_NaN();
        if (text == "+Inf") return std::numeric_limits<double>::infinity();
        if (text == "-Inf") return -std::numeric_limits<double>::infinity();
    }
    if (tagged.contains("bytes")) {
        const auto encoded = tagged.value("bytes").toString().toLatin1();
        const auto bytes = QByteArray::fromBase64(encoded);
        if (bytes.toBase64() == encoded) return bytes;
    }
    native::fail("NebulaGraph 客户端返回了无效的值");
}

class NebulaDatabase final : public Database {
    QProcess process_;
    QString version_;
    const int queryMs_;

    void stop() {
        if (process_.state() == QProcess::NotRunning) return;
        process_.kill();
        process_.waitForFinished(1000);
    }

    QJsonObject request(const QJsonObject &message, const Cancellation &cancel, int timeoutMs) {
        if (cancel->load()) throw Interrupted{};
        QByteArray data = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
        if (data.size() >= maxRequestBytes) native::fail("NebulaGraph 请求超过上限");
        if (process_.state() != QProcess::Running || process_.write(data) != data.size()) {
            stop();
            native::fail("NebulaGraph 客户端已断开");
        }
        QByteArray reply;
        const auto deadline = QDeadlineTimer(timeoutMs);
        while (!deadline.hasExpired()) {
            if (cancel->load()) {
                stop();
                throw Interrupted{};
            }
            reply += process_.readAllStandardOutput();
            if (reply.size() > maxReplyBytes) {
                stop();
                native::fail("NebulaGraph 客户端响应超过上限");
            }
            if (reply.endsWith('\n')) {
                const auto document = QJsonDocument::fromJson(reply);
                if (document.isObject()) return document.object();
                stop();
                native::fail("NebulaGraph 客户端响应格式无效");
            }
            if (process_.state() == QProcess::NotRunning) break;
            process_.waitForReadyRead(int(qMin<qint64>(40,deadline.remainingTime())));
        }
        stop();
        native::fail(deadline.hasExpired() ? "NebulaGraph 请求超时" : "NebulaGraph 客户端异常退出");
    }

    QueryResult run(const QString &sql, const QString &scope, QueryLimits limits, const Cancellation &cancel) {
        native::Collector out(limits);
        try {
            if (sql.trimmed().isEmpty() || sql.contains(QChar(0))) native::fail("请填写有效的 nGQL 查询");
            const auto reply = request({{"operation","query"},{"query",sql},{"space",scope},
                {"maxRows",limits.maxRows},{"maxCell",limits.maxCellBytes},
                {"maxBytes",int(qMin<qint64>(maxResultBytes,limits.maxBytes))}},cancel,queryMs_);
            if (reply.value("disconnected").toBool()) stop();
            out.result.error = reply.value("error").toString();
            if (!out.result.error.isEmpty()) return out.result;
            const auto columns = reply.value("columns").toArray(), types = reply.value("types").toArray();
            if (columns.size() > 1024 || columns.size() != types.size())
                native::fail("NebulaGraph 客户端返回了无效的列");
            for (int i = 0; i < columns.size(); ++i) {
                out.result.columns << columns[i].toString();
                out.result.columnTypes << types[i].toString();
            }
            for (const auto &entry : reply.value("rows").toArray()) {
                if (cancel->load()) throw Interrupted{};
                const auto cells = entry.toArray();
                if (cells.size() != columns.size()) native::fail("NebulaGraph 客户端返回了无效的行");
                QVector<QVariant> row;
                row.reserve(cells.size());
                for (const auto &cell : cells) row << decodeCell(cell);
                if (!out.add(std::move(row))) break;
            }
            out.result.truncated |= reply.value("truncated").toBool();
            out.result.cellTruncated = reply.value("cellTruncated").toBool();
        } catch (const Interrupted &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        return std::move(out.result);
    }

public:
    explicit NebulaDatabase(const ConnectionProfile &profile)
        : queryMs_(1000 * qBound(1,profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30,600)) {
        const auto path = workerPath();
        if (path.isEmpty()) native::fail("当前安装未包含 NebulaGraph 客户端");
        const int connectMs = 1000 * qBound(1,profile.advanced.connectTimeout,600);
        QByteArray ca;
        if (profile.tls && !profile.ssl.caFile.isEmpty()) {
            QFile file(profile.ssl.caFile);
            if (!file.open(QIODevice::ReadOnly) || file.size() > 1024*1024)
                native::fail("无法读取 NebulaGraph CA 证书");
            ca = file.readAll();
        }
        process_.setStandardErrorFile(QProcess::nullDevice());
        process_.start(path,QStringList{});
        if (!process_.waitForStarted(connectMs)) native::fail("无法启动 NebulaGraph 客户端");
        try {
            const auto ready = request({{"operation","open"},{"host",profile.host},{"port",profile.port},
                {"user",profile.user},{"password",profile.password},{"space",profile.database},{"tls",profile.tls},
                {"ca",QString::fromUtf8(ca)},{"timeoutMs",qMax(connectMs,queryMs_)}},cancellation(),connectMs);
            const auto error = ready.value("error").toString();
            if (!error.isEmpty()) native::fail(error);
            if (ready.value("session").toString().isEmpty()) native::fail("NebulaGraph 未返回会话");
            version_ = ready.value("version").toString();
        } catch (...) {
            stop();
            throw;
        }
    }

    ~NebulaDatabase() override {
        process_.closeWriteChannel();
        if (process_.state() != QProcess::NotRunning && !process_.waitForFinished(500)) stop();
    }

    bool healthy() const override { return process_.state() == QProcess::Running; }
    QString serverVersion() override { return version_; }
    QStringList tables() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return run(sql,{},limits,cancel);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent,const Cancellation &cancel) override {
        CatalogResult out;
        if (cancel->load()) {
            out.cancelled = true;
            return out;
        }
        const auto add = [&](const QString &kind,const QString &name,const QString &detail,bool expandable) {
            auto node = parent;
            node.kind = kind;
            node.name = name;
            node.detail = detail;
            node.expandable = expandable;
            if (kind == "nebulaSpace") node.database = name;
            if (kind == "nebulaTag" || kind == "nebulaEdge") node.object = name;
            out.nodes << std::move(node);
        };
        if (parent.kind == "nebulaSpace") {
            add("nebulaTags","标签（Tag）",{},true);
            add("nebulaEdges","边类型（Edge）",{},true);
            return out;
        }
        QString query, kind;
        if (parent.kind == "connection") {
            query = "SHOW SPACES";
            kind = "nebulaSpace";
        } else if (parent.kind == "nebulaTags" || parent.kind == "nebulaEdges") {
            const bool edge = parent.kind == "nebulaEdges";
            query = edge ? "SHOW EDGES" : "SHOW TAGS";
            kind = edge ? "nebulaEdge" : "nebulaTag";
        } else if (parent.kind == "nebulaTag" || parent.kind == "nebulaEdge") {
            if (parent.object.contains('`') || parent.object.contains(QChar(0))) {
                out.error = "NebulaGraph 对象名无效";
                return out;
            }
            query = (parent.kind == "nebulaEdge" ? "DESCRIBE EDGE `" : "DESCRIBE TAG `") + parent.object + '`';
            kind = "column";
        } else {
            return out;
        }
        const auto result = run(query,parent.kind == "connection" ? QString{} : parent.database,{2000,1024*1024,2048},cancel);
        out.error = result.error;
        out.cancelled = result.cancelled;
        out.truncated = result.truncated || result.cellTruncated;
        for (const auto &row : result.rows) {
            const auto name = row.value(0).toString();
            if (!name.isEmpty()) add(kind,name,kind == "column" ? row.value(1).toString() : QString{},kind != "column");
        }
        return out;
    }
};
}

bool nebulaWorkerAvailable() { return !workerPath().isEmpty(); }

std::unique_ptr<Database> connectNebula(const ConnectionProfile &profile) {
    return std::make_unique<NebulaDatabase>(profile);
}
}
