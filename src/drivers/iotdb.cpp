#include "navidog/catalog.hpp"
#include "navidog/database.hpp"
#include "navidog/database_sql.hpp"
#include "collector.hpp"
#include <Session.h>
#include <QDate>
#include <QScopeGuard>

namespace navidog {
namespace {
using native::fail;

QString clipped(const std::string &value,native::Collector &out) {
    const auto limit = size_t(out.limits.maxCellBytes);
    auto bytes = qMin(value.size(),limit);
    if (bytes < value.size()) {
        while (bytes > 0 && (quint8(value[bytes]) & 0xc0) == 0x80) --bytes;
        out.result.cellTruncated = true;
    }
    return QString::fromUtf8(value.data(),qsizetype(bytes));
}
QVariant readValue(SessionDataSet::DataIterator &row,int index,const QString &type,native::Collector &out) {
    if (row.isNullByIndex(index)) return {};
    if (type == "BOOLEAN") return row.getBooleanByIndex(index).value();
    if (type == "INT32") return row.getIntByIndex(index).value();
    if (type == "INT64" || type == "TIMESTAMP") return QVariant::fromValue<qlonglong>(row.getLongByIndex(index).value());
    if (type == "FLOAT") return double(row.getFloatByIndex(index).value());
    if (type == "DOUBLE") return row.getDoubleByIndex(index).value();
    if (type == "DATE") {
        const auto value = row.getDateByIndex(index);
        if (!value || value.value().is_not_a_date()) return {};
        const auto &date = value.value();
        return QDate(date.year(),date.month(),date.day()).toString(Qt::ISODate);
    }
    const auto field = row.getStringByIndex(index);
    if (!field) return {};
    if (type == "BLOB" || type == "OBJECT") {
        const auto &bytes = field.value();
        const auto size = qMin(bytes.size(),size_t(out.limits.maxCellBytes));
        if (size < bytes.size()) out.result.cellTruncated = true;
        return QByteArray(bytes.data(),qsizetype(size));
    }
    return clipped(field.value(),out);
}

std::unique_ptr<Session> openSession(const ConnectionProfile &profile) {
    AbstractSessionBuilder options;
    auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
    if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1,host.size()-2);
    options.host = host.toStdString();
    options.rpcPort = profile.transportPort ? profile.transportPort : profile.port;
    options.username = profile.user.toStdString();
    options.password = profile.password.toStdString();
    options.zoneId = "UTC";
    options.fetchSize = 128;
    options.connectTimeoutMs = profile.advanced.connectTimeout * 1000;
    options.enableAutoFetch = false;
    options.enableRedirections = false;
    if (profile.iotdbTable) {
        options.sqlDialect = "table";
        options.database = profile.database.toStdString();
    }
    auto session = std::make_unique<Session>(&options);
    session->open(false,options.connectTimeoutMs);
    return session;
}

class IoTDatabase final : public Database {
public:
    explicit IoTDatabase(const ConnectionProfile &profile)
        : table_(profile.iotdbTable), timeoutMs_(1000LL * (profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30)),
          session_(openSession(profile)) {
        const auto version = execute("SHOW VERSION",{1,4096,128},cancellation());
        if (!version.error.isEmpty()) fail(version.error);
        version_ = version.rows.value(0).value(0).toString();
        if (version_.isEmpty()) fail("IoTDB 未返回服务版本");
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    bool healthy() const override { return connected_; }
    QString serverVersion() override { return version_; }
    QStringList tables() override {
        if (!table_ || session_->getDatabase().empty()) return {};
        auto tables = execute("SHOW TABLES",{10000,8*1024*1024,1024},cancellation());
        if (!tables.error.isEmpty()) fail(tables.error);
        QStringList names;
        for (const auto &row : tables.rows) names << row.value(0).toString();
        return names;
    }
    QueryResult execute(const QString &query,QueryLimits limits,const Cancellation &token) override {
        native::Collector out(limits);
        if (token && token->load()) { out.result.cancelled = true; return out.result; }
        const auto dialect = scriptDialect(DatabaseKind::IoTDb, table_);
        native::validate(query,dialect);
        const auto bytes = query.toUtf8();
        if (bytes.size() > 1024*1024) fail("IoTDB SQL 超过大小限制");
        const auto tokens = sql::lex(std::string_view(bytes.constData(),size_t(bytes.size())),dialect);
        QByteArray first;
        for (const auto &part : tokens.tokens) {
            if (part.kind == sql::TokenKind::Comment) continue;
            first = bytes.mid(part.begin,part.end-part.begin).toUpper();
            break;
        }
        const bool returnsRows=first == "SELECT" || first == "SHOW" || first == "DESCRIBE" || first == "DESC" ||
                first == "EXPLAIN" || first == "WITH" || first == "COUNT" || first == "LIST";
        try {
            if (returnsRows) {
                auto data = session_->executeQueryStatement(bytes.toStdString(),timeoutMs_);
                QScopeGuard close([&] {
                    try { data->closeOperationHandle(); }
                    catch (const IoTDBConnectionException &) { connected_ = false; }
                    catch (const IoTDBException &) {}
                });
                const auto &columns = data->getColumnNames();
                const auto &types = data->getColumnTypeList();
                if (columns.size() > 1024 || columns.size() != types.size()) fail("IoTDB 返回的字段目录无效");
                for (size_t column = 0; column < columns.size(); ++column) {
                    const auto &name = columns[column];
                    const auto &type = types[column];
                    out.result.columns << QString::fromUtf8(name.data(),qsizetype(qMin(name.size(),size_t(512))));
                    out.result.columnTypes << QString::fromStdString(type);
                }
                data->setFetchSize(qMin(128,limits.maxRows + 1));
                auto rows = data->getIterator();
                for (;;) {
                    if (token && token->load()) { out.result.cancelled = true; break; }
                    if (!rows.next()) break;
                    if (out.result.rows.size() >= limits.maxRows) { out.result.truncated = true; break; }
                    QVector<QVariant> values;
                    values.reserve(qsizetype(columns.size()));
                    qint64 rowBytes = 64 + qint64(columns.size()) * 48;
                    for (size_t col = 0; col < columns.size(); ++col) {
                        const auto value = readValue(rows,int(col + 1),out.result.columnTypes[qsizetype(col)],out);
                        rowBytes += value.userType() == QMetaType::QByteArray ? value.toByteArray().size() : value.toString().size()*2;
                        if (rowBytes > limits.maxBytes - out.result.cachedBytes) {
                            out.result.truncated = true;
                            return out.result;
                        }
                        values << value;
                    }
                    if (!out.add(std::move(values))) break;
                }
            } else {
                session_->executeNonQueryStatement(bytes.toStdString());
            }
        } catch (const IoTDBConnectionException &error) {
            connected_ = false;
            out.result.executionUnknown = !returnsRows;
            out.result.error = QString::fromUtf8(error.what());
        } catch (const IoTDBException &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        return out.result;
    }
private:
    bool table_;
    int64_t timeoutMs_;
    std::unique_ptr<Session> session_;
    QString version_;
    bool connected_ = true;
};
}

std::unique_ptr<Database> connectIoTDb(const ConnectionProfile &profile) {
    return std::make_unique<IoTDatabase>(profile);
}
}
