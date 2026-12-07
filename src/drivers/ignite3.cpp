#include "navidog/database.hpp"
#include "collector.hpp"
#include <ignite/client/basic_authenticator.h>
#include <ignite/client/cancel_handle.h>
#include <ignite/client/ignite_client.h>
#include <QDateTime>
#include <QSemaphore>
#include <QStringDecoder>
#include <QTimeZone>
#include <thread>
#include <cstring>
#include <sstream>

namespace navidog {
namespace {
using Type=ignite::ignite_type;
using native::fail;

QString date(const ignite::ignite_date &value) {
    return QDate(value.get_year(),value.get_month(),value.get_day_of_month()).toString(Qt::ISODate);
}
QString time(const ignite::ignite_time &value) {
    return QTime(value.get_hour(),value.get_minute(),value.get_second()).toString("HH:mm:ss")
        +'.'+QString::number(value.get_nano()).rightJustified(9,'0');
}
template<class T>
QString display(const T &value) {
    std::ostringstream text;
    text << value;
    return QString::fromStdString(text.str());
}
const char *typeName(Type t) {
    switch (t) {
    case Type::BOOLEAN: return "BOOLEAN";
    case Type::INT8: return "TINYINT";
    case Type::INT16: return "SMALLINT";
    case Type::INT32: return "INTEGER";
    case Type::INT64: return "BIGINT";
    case Type::FLOAT: return "REAL";
    case Type::DOUBLE: return "DOUBLE";
    case Type::DECIMAL: return "DECIMAL";
    case Type::DATE: return "DATE";
    case Type::TIME: return "TIME";
    case Type::DATETIME: return "TIMESTAMP";
    case Type::TIMESTAMP: return "TIMESTAMP WITH LOCAL TIME ZONE";
    case Type::UUID: return "UUID";
    case Type::STRING: return "VARCHAR";
    case Type::BYTE_ARRAY: return "VARBINARY";
    case Type::PERIOD: return "PERIOD";
    case Type::DURATION: return "DURATION";
    case Type::NIL: return "NULL";
    case Type::UNDEFINED: return "";
    }
    return "";
}

QVariant resultValue(const ignite::primitive &value,native::Collector &collector) {
    switch (value.get_type()) {
    case Type::NIL: return {};
    case Type::BOOLEAN: return value.get<bool>();
    case Type::INT8: return value.get<int8_t>();
    case Type::INT16: return value.get<int16_t>();
    case Type::INT32: return value.get<int32_t>();
    case Type::INT64: return QVariant::fromValue<qlonglong>(value.get<int64_t>());
    case Type::FLOAT: return double(value.get<float>());
    case Type::DOUBLE: return value.get<double>();
    case Type::DECIMAL: return display(value.get<ignite::big_decimal>());
    case Type::DATE: return date(value.get<ignite::ignite_date>());
    case Type::TIME: return time(value.get<ignite::ignite_time>());
    case Type::DATETIME: {
        const auto &v=value.get<ignite::ignite_date_time>();
        return date(v.date())+'T'+time(v.time());
    }
    case Type::TIMESTAMP: {
        const auto &v=value.get<ignite::ignite_timestamp>();
        return QDateTime::fromSecsSinceEpoch(v.get_epoch_second(),QTimeZone::utc()).toString("yyyy-MM-dd'T'HH:mm:ss")
            +'.'+QString::number(v.get_nano()).rightJustified(9,'0')+'Z';
    }
    case Type::UUID: return display(value.get<ignite::uuid>());
    case Type::STRING: {
        const auto &text=value.get<std::string>();
        auto length=qMin(text.size(),size_t(collector.limits.maxCellBytes));
        if (length<text.size()) {
            collector.result.cellTruncated=true;
            while (length && (uchar(text[length])&0xc0)==0x80) --length;
        }
        QStringDecoder decode(QStringDecoder::Utf8);
        const QString decoded=decode(QByteArrayView(text.data(),qsizetype(length)));
        if (collector.limits.rejectInvalidTextEncoding && decode.hasError())
            fail("Ignite 3 返回无法无损导出的 UTF-8 文本。");
        return decoded;
    }
    case Type::BYTE_ARRAY: {
        const auto &binary=value.get<std::vector<std::byte>>();
        const auto length=qMin(binary.size(),size_t(collector.limits.maxCellBytes));
        collector.result.cellTruncated|=binary.size()>length;
        return QByteArray(binary.empty()?"":reinterpret_cast<const char*>(binary.data()),int(length));
    }
    case Type::PERIOD: {
        const auto &v=value.get<ignite::ignite_period>();
        return QString("%1Y %2M %3D").arg(v.get_years()).arg(v.get_months()).arg(v.get_days());
    }
    case Type::DURATION: {
        const auto &v=value.get<ignite::ignite_duration>();
        return QString("%1s %2ns").arg(v.get_seconds()).arg(v.get_nano());
    }
    case Type::UNDEFINED: fail("Ignite 3 返回未知字段类型");
    }
    return {};
}

ignite::primitive parameter(const QVariant &value) {
    if (!value.isValid() || value.isNull()) return {};
    switch (value.userType()) {
    case QMetaType::Bool: return value.toBool();
    case QMetaType::Int: return int32_t(value.toInt());
    case QMetaType::LongLong: return int64_t(value.toLongLong());
    case QMetaType::Double: return value.toDouble();
    case QMetaType::QByteArray: {
        const auto bytes=value.toByteArray();
        std::vector<std::byte> out(bytes.size());
        if (!out.empty()) std::memcpy(out.data(),bytes.constData(),bytes.size());
        return out;
    }
    default: return value.toString().toStdString();
    }
}

ignite::ignite_client start(const ConnectionProfile &p) {
    auto host=p.transportHost.isEmpty()?p.host:p.transportHost;
    if (host.contains(':') && !host.startsWith('[')) host='['+host+']';
    const auto address=(host+':'+QString::number(p.transportPort?p.transportPort:p.port)).toStdString();
    ignite::ignite_client_configuration cfg({address});
    if (!p.user.isEmpty())
        cfg.set_authenticator(std::make_shared<ignite::basic_authenticator>(p.user.toStdString(),p.password.toStdString()));
    return ignite::ignite_client::start(cfg,std::chrono::seconds(p.advanced.connectTimeout));
}

class IgniteDatabase final : public Database {
    ignite::ignite_client client_;
    std::optional<ignite::transaction> transaction_;
    std::string schema_;
    std::chrono::milliseconds timeout_;
    bool autoCommit_=true;
    bool transactionOutcomeUnknown_=false;
public:
    explicit IgniteDatabase(const ConnectionProfile &p)
        : client_(start(p)),schema_(p.database.isEmpty()?"PUBLIC":p.database.toStdString()),
          timeout_(std::chrono::seconds(p.advanced.readTimeout>0?p.advanced.readTimeout:60)) {}
    TransactionState transactionState() const override {
        if (transactionOutcomeUnknown_) return TransactionState::Unknown;
        return transaction_?TransactionState::Active:TransactionState::Idle;
    }
    bool healthy() const override { return !transactionOutcomeUnknown_; }
    QString serverVersion() override { return {}; }
    void setAutoCommit(bool enabled) override { if (!transaction_ || !enabled) autoCommit_=enabled; }
    void setQuerySchema(const QString &schema,const Cancellation &cancel) override {
        const auto result=executeBound("SELECT SCHEMA_NAME FROM SYSTEM.SCHEMAS WHERE SCHEMA_NAME=?",
            {schema},{1},cancel);
        if (result.cancelled) fail("Ignite 3 Schema 切换已取消");
        if (!result.error.isEmpty()) fail(result.error);
        if (result.rows.isEmpty()) fail("Ignite 3 Schema 不存在");
        schema_=schema.toStdString();
    }
    QStringList tables() override {
        const auto result=executeBound("SELECT TABLE_NAME FROM SYSTEM.TABLES WHERE SCHEMA_NAME=? ORDER BY TABLE_NAME",
            {QString::fromStdString(schema_)},{1000},cancellation());
        QStringList out;
        for (const auto &row : result.rows) out << row.value(0).toString();
        return out;
    }
    QueryResult transaction(TransactionAction action,const Cancellation &cancel) override {
        QueryResult result;
        if (cancel->load()) { result.cancelled=true; return result; }
        if (transactionOutcomeUnknown_) {
            result.error="Ignite 3 未能确认先前事务结果，请重新连接并核对数据。";
            return result;
        }
        try {
            if (action==TransactionAction::Begin) {
                if (!transaction_) transaction_.emplace(client_.get_transactions().begin());
            } else if (transaction_ && action!=TransactionAction::None) {
                auto active=std::move(*transaction_);
                transaction_.reset();
                transactionOutcomeUnknown_=true;
                if (action==TransactionAction::Commit) active.commit();
                else active.rollback();
                transactionOutcomeUnknown_=false;
            }
        } catch (const std::exception &error) {
            result.error=QString::fromUtf8(error.what());
            result.executionUnknown=transactionOutcomeUnknown_;
        }
        return result;
    }
    QueryResult execute(const QString &sql,QueryLimits limits,const Cancellation &cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString &sql,const QVector<QVariant> &values,QueryLimits limits,
                             const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &out=collector.result;
        if (cancel->load()) { out.cancelled=true; return out; }
        if (transactionOutcomeUnknown_) {
            out.error="Ignite 3 未能确认先前事务结果，请重新连接并核对数据。";
            return out;
        }
        try {
            native::validate(sql,sql::Dialect::PostgreSQL);
            std::vector<ignite::primitive> parameters;
            parameters.reserve(values.size());
            for (const auto &value:values) parameters.push_back(parameter(value));
            const auto handle=ignite::cancel_handle::create();
            QSemaphore done;
            std::thread watcher([&] {
                while (!done.tryAcquire(1,25)) {
                    if (cancel->load()) {
                        try { handle->cancel_async([](ignite::ignite_result<void>) {}); }
                        catch (const std::exception &) {}
                        break;
                    }
                }
            });
            struct Join {
                QSemaphore &done;
                std::thread &thread;
                ~Join(){done.release();thread.join();}
            } join{done,watcher};
            ignite::sql_statement statement(sql.toStdString(),timeout_,schema_,qMin(256,limits.maxRows+1),{},"UTC");
            if (!autoCommit_ && !transaction_) transaction_.emplace(client_.get_transactions().begin());
            auto result=client_.get_sql().execute(transaction_?&*transaction_:nullptr,
                handle->get_token().get(),statement,std::move(parameters));
            struct Close {
                ignite::result_set &result;
                ~Close(){try { result.close(); } catch (const std::exception &) {}}
            } close{result};
            out.affectedRows=qMax<int64_t>(0,result.affected_rows());
            if (!result.has_rowset()) { out.cancelled=cancel->load(); return out; }
            const auto &columns=result.metadata().columns();
            if (columns.size()>4096) fail("Ignite 3 返回的查询列数超出限制");
            for (const auto &col:columns) {
                out.columns<<QString::fromStdString(col.name());
                auto type=QString::fromLatin1(typeName(col.type()));
                if ((col.type()==Type::TIME || col.type()==Type::DATETIME || col.type()==Type::TIMESTAMP) && col.precision()>=0) {
                    const auto suffix=type.indexOf(' ');
                    type.insert(suffix<0 ? type.size() : suffix,"("+QString::number(col.precision())+")");
                }
                out.columnTypes<<type;
            }
            while (!cancel->load() && !out.truncated) {
                for (const auto &tuple:result.current_page()) {
                    if (cancel->load()) break;
                    if (size_t(tuple.column_count())!=columns.size()) fail("Ignite 3 返回了无效的结果行");
                    QVector<QVariant> row;
                    row.reserve(tuple.column_count());
                    for (int i=0;i<tuple.column_count();++i) row<<resultValue(tuple.get(i),collector);
                    if (!collector.add(std::move(row))) break;
                }
                if (preview_ && !out.rows.isEmpty()) preview_(out);
                if (out.truncated || cancel->load() || !result.has_more_pages()) break;
                result.fetch_next_page();
            }
        } catch (const ignite::ignite_error &error) {
            const auto code=error.get_status_code();
            out.executionUnknown=code==ignite::error::code::CONNECTION ||
                code==ignite::error::code::NODE_LEFT || code==ignite::error::code::PROTOCOL;
            if (!cancel->load()) out.error=QString::fromUtf8(error.what());
        } catch (const std::exception &error) {
            if (!cancel->load()) out.error=QString::fromUtf8(error.what());
        }
        out.cancelled=cancel->load();
        return out;
    }
};
}

std::unique_ptr<Database> connectIgnite3(const ConnectionProfile &profile) {
    return std::make_unique<IgniteDatabase>(profile);
}
}
