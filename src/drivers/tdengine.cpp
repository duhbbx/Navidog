#include "navidog/database.hpp"
#include "navidog/tdengine.hpp"
#include <QFileInfo>
#include "collector.hpp"
#include <taosws.h>
#include <QDateTime>
#include <QLibrary>
#include <QTimeZone>
#include <QUrl>
#include <cstring>
#include <limits>

namespace navidog {
namespace {
using native::fail;

class TdLibrary {
    QLibrary library_;
protected:
    template<class Function>
    Function symbol(const char *name) {
        const auto fn=library_.resolve(name);
        if (!fn) fail(QString("TDengine 客户端缺少 %1").arg(QString::fromLatin1(name)));
        return reinterpret_cast<Function>(fn);
    }
    explicit TdLibrary(const QString& path) : library_(path) {}
};
class WsApi : TdLibrary {
public:
    decltype(&ws_connect) connect;
    decltype(&ws_close) close;
    decltype(&ws_get_server_info) version;
    decltype(&ws_query_timeout) query;
    decltype(&ws_stop_query) stop;
    decltype(&ws_free_result) free;
    decltype(&ws_errno) code;
    decltype(&ws_errstr) error;
    decltype(&ws_num_fields) count;
    decltype(&ws_fetch_fields) fields;
    decltype(&ws_fetch_raw_block) fetch;
    decltype(&ws_get_value_in_block) cell;
    decltype(&ws_result_precision) precision;
    decltype(&ws_affected_rows) affected;
    decltype(&ws_data_type) type;
    explicit WsApi(const QString &path)
        : TdLibrary(path),
          connect(symbol<decltype(connect)>("ws_connect")),
          close(symbol<decltype(close)>("ws_close")),
          version(symbol<decltype(version)>("ws_get_server_info")),
          query(symbol<decltype(query)>("ws_query_timeout")),
          stop(symbol<decltype(stop)>("ws_stop_query")),
          free(symbol<decltype(free)>("ws_free_result")),
          code(symbol<decltype(code)>("ws_errno")),
          error(symbol<decltype(error)>("ws_errstr")),
          count(symbol<decltype(count)>("ws_num_fields")),
          fields(symbol<decltype(fields)>("ws_fetch_fields")),
          fetch(symbol<decltype(fetch)>("ws_fetch_raw_block")),
          cell(symbol<decltype(cell)>("ws_get_value_in_block")),
          precision(symbol<decltype(precision)>("ws_result_precision")),
          affected(symbol<decltype(affected)>("ws_affected_rows")),
          type(symbol<decltype(type)>("ws_data_type")) {}
};

template<class T>
T numeric(const void *data,int bytes) {
    if (bytes!=int(sizeof(T))) fail("TDengine 数值的字节长度无效");
    T value{};
    std::memcpy(&value,data,sizeof(T));
    return value;
}

QString timestamp(qint64 ticks,int precision) {
    const auto multiplier=precision==2 ? 1000000000LL : precision==1 ? 1000000LL : 1000LL;
    const auto decimals=precision==2 ? 9 : precision==1 ? 6 : 3;
    auto seconds=ticks/multiplier;
    auto fraction=ticks%multiplier;
    if (fraction<0) { --seconds; fraction+=multiplier; }
    const auto date=QDateTime::fromSecsSinceEpoch(seconds,QTimeZone::utc());
    if (!date.isValid()) return QString::number(ticks);
    return date.toString("yyyy-MM-dd'T'HH:mm:ss") + '.' + QString::number(fraction).rightJustified(decimals,'0') + 'Z';
}

QVariant readCell(uint8_t type,const void *data,int size,int precision,native::Collector &collector) {
    if (!data) return {};
    if (size<0) fail("TDengine 单元格长度无效");
    switch (type) {
    case TSDB_DATA_TYPE_BOOL: return numeric<quint8>(data,size)!=0;
    case TSDB_DATA_TYPE_TINYINT: return numeric<qint8>(data,size);
    case TSDB_DATA_TYPE_SMALLINT: return numeric<qint16>(data,size);
    case TSDB_DATA_TYPE_INT: return numeric<qint32>(data,size);
    case TSDB_DATA_TYPE_BIGINT: return QVariant::fromValue<qlonglong>(numeric<qint64>(data,size));
    case TSDB_DATA_TYPE_UTINYINT: return numeric<quint8>(data,size);
    case TSDB_DATA_TYPE_USMALLINT: return numeric<quint16>(data,size);
    case TSDB_DATA_TYPE_UINT: return numeric<quint32>(data,size);
    case TSDB_DATA_TYPE_UBIGINT: return QVariant::fromValue<qulonglong>(numeric<quint64>(data,size));
    case TSDB_DATA_TYPE_FLOAT: return double(numeric<float>(data,size));
    case TSDB_DATA_TYPE_DOUBLE: return numeric<double>(data,size);
    case TSDB_DATA_TYPE_TIMESTAMP: return timestamp(numeric<qint64>(data,size),precision);
    }
    const auto bytes=static_cast<const char *>(data);
    auto length=qMin(size,collector.limits.maxCellBytes);
    collector.result.cellTruncated |= size>length;
    if (type==TSDB_DATA_TYPE_VARCHAR || type==TSDB_DATA_TYPE_NCHAR || type==TSDB_DATA_TYPE_JSON) {
        if (size>length) while (length>0 && (uchar(bytes[length])&0xc0)==0x80) --length;
        return QString::fromUtf8(bytes,length);
    }
    return QByteArray(bytes,length);
}

class TdDatabase final : public Database {
    WsApi api_;
    std::unique_ptr<WS_TAOS,decltype(&ws_close)> db_;
    QString version_;
    int timeout_;

    static QByteArray address(const ConnectionProfile &p) {
        QUrl dsn;
        dsn.setScheme(p.tls?"taos+wss":"taos+ws");
        auto host=p.transportHost.isEmpty()?p.host:p.transportHost;
        if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
        dsn.setHost(host);
        dsn.setPort(p.transportPort?p.transportPort:p.port);
        dsn.setUserName(p.user);
        dsn.setPassword(p.password);
        if (!p.database.isEmpty()) dsn.setPath('/'+p.database);
        if (!dsn.isValid() || dsn.host().isEmpty()) fail("TDengine WebSocket 地址无效");
        return dsn.toEncoded();
    }

public:
    explicit TdDatabase(const ConnectionProfile &profile)
        : api_(profile.tdWsLibrary),db_(nullptr,api_.close),
          timeout_(qBound(1,profile.advanced.readTimeout>0?profile.advanced.readTimeout:30,600)) {
        auto dsn=address(profile);
        db_.reset(api_.connect(dsn.constData()));
        dsn.fill('\0');
        if (!db_) fail(QString("TDengine WebSocket 连接失败（代码 %1）").arg(api_.code(nullptr)));
        version_=QString::fromUtf8(api_.version(db_.get()));
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QString serverVersion() override { return version_; }
    QStringList tables() override {
        const auto result=execute("SHOW TABLES",{1000},cancellation());
        QStringList out;
        for (const auto &row:result.rows) out<<row.value(0).toString();
        return out;
    }
    QueryResult execute(const QString &sql,QueryLimits limits,const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &out=collector.result;
        try {
            native::validate(sql,sql::Dialect::Tdengine,definitionMode_);
            if (cancel->load()) { out.cancelled=true; return out; }
            std::unique_ptr<WS_RES,decltype(&ws_free_result)> result(
                api_.query(db_.get(),sql.toUtf8().constData(),timeout_),api_.free);
            const auto errorCode=api_.code(result.get());
            if (cancel->load() || !result || ((quint32(errorCode)&0xff00)==0xe000))
                out.executionUnknown=true;
            if (!cancel->load() && (!result || errorCode))
                fail(QString::fromUtf8(api_.error(result.get())));
            if (result && countResult(result.get(),collector,cancel)) api_.stop(result.get());
        } catch (const std::exception &error) {
            if (!cancel->load()) out.error=QString::fromUtf8(error.what());
        }
        out.cancelled=cancel->load();
        return out;
    }
private:
    bool countResult(WS_RES *result,native::Collector &collector,const Cancellation &cancel) {
        if (cancel->load()) return true;
        auto &data=collector.result;
        const auto fields=api_.count(result);
        if (fields<0 || fields>4096) fail("TDengine 查询列数超过限制");
        if (!fields) { data.affectedRows=api_.affected(result); return false; }
        const auto metadata=api_.fields(result);
        if (!metadata) fail("TDengine 未返回查询字段");
        for (int i=0;i<fields;++i) {
            data.columns << QString::fromUtf8(metadata[i].name,int(strnlen(metadata[i].name,sizeof(metadata[i].name))));
            data.columnTypes << QString::fromUtf8(api_.type(metadata[i].type));
        }
        const auto precision=api_.precision(result);
        while (!cancel->load()) {
            const void *block=nullptr;
            int32_t rows=0;
            const auto code=api_.fetch(result,&block,&rows);
            if (code) fail(QString::fromUtf8(api_.error(result)));
            if (!rows) return false;
            if (!block || rows<0) fail("TDengine 返回了无效的结果块");
            for (int row=0;row<rows;++row) {
                if (cancel->load()) return true;
                QVector<QVariant> values;
                values.reserve(fields);
                for (int col=0;col<fields;++col) {
                    uint8_t type=0;
                    uint32_t size=0;
                    const auto value=api_.cell(result,row,col,&type,&size);
                    if (size>uint32_t(std::numeric_limits<int>::max())) fail("TDengine 单元格长度超出限制");
                    values << readCell(type,value,int(size),precision,collector);
                }
                if (!collector.add(std::move(values))) return true;
            }
            if (preview_) preview_(data);
        }
        return true;
    }
};

// Public TDengine 3.x taos.h ABI. The native library is loaded at runtime,
// independently from the WebSocket-only SDK used to build Navidog.
struct NativeTdField {
    char name[65];
    int8_t type;
    int32_t bytes;
};
class NativeTdApi : TdLibrary {
public:
    using Handle = void;
    using Row = void**;
    using Open = Handle* (*)(const char*, const char*, const char*, const char*, uint16_t);
    using Close = void (*)(Handle*);
    using Query = Handle* (*)(Handle*, const char*);
    using Version = const char* (*)(Handle*);
    using Count = int (*)(Handle*);
    using Fields = NativeTdField* (*)(Handle*);
    using Fetch = Row (*)(Handle*);
    using Lengths = int* (*)(Handle*);
    using Type = const char* (*)(int);

    Open open;
    Close close;
    Query query;
    Version version,error;
    Count code,count,affected,precision;
    Fields fields;
    Fetch fetch;
    Lengths lengths;
    Type type;
    Close free,stop;

    explicit NativeTdApi(const QString& path) : TdLibrary(path),
        open(symbol<Open>("taos_connect")),close(symbol<Close>("taos_close")),
        query(symbol<Query>("taos_query")),version(symbol<Version>("taos_get_server_info")),
        error(symbol<Version>("taos_errstr")),code(symbol<Count>("taos_errno")),
        count(symbol<Count>("taos_num_fields")),affected(symbol<Count>("taos_affected_rows")),
        precision(symbol<Count>("taos_result_precision")),fields(symbol<Fields>("taos_fetch_fields")),
        fetch(symbol<Fetch>("taos_fetch_row")),lengths(symbol<Lengths>("taos_fetch_lengths")),
        type(symbol<Type>("taos_data_type")),free(symbol<Close>("taos_free_result")),
        stop(symbol<Close>("taos_stop_query")) {}
};

class NativeTdDatabase final : public Database {
    NativeTdApi api_;
    std::unique_ptr<NativeTdApi::Handle,NativeTdApi::Close> connection_;
    QString version_;
public:
    explicit NativeTdDatabase(const ConnectionProfile& profile)
        : api_(profile.tdWsLibrary),connection_(nullptr,api_.close) {
        if (profile.tls) fail("libtaos 原生端口请配置服务端支持的 TCP 会话，WSS 请使用 libtaosws");
        const auto host=(profile.transportHost.isEmpty()?profile.host:profile.transportHost).toUtf8();
        const auto user=profile.user.toUtf8();
        auto password=profile.password.toUtf8();
        const auto db=profile.database.toUtf8();
        connection_.reset(api_.open(host.constData(),user.constData(),password.constData(),
                                    db.isEmpty()?nullptr:db.constData(),
                                    uint16_t(profile.transportPort?profile.transportPort:profile.port)));
        password.fill('\0');
        if (!connection_) fail(QString("TDengine 原生连接失败（代码 %1）").arg(api_.code(nullptr)));
        version_=QString::fromUtf8(api_.version(connection_.get()));
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QString serverVersion() override { return version_; }
    QStringList tables() override {
        const auto listed=execute("SHOW TABLES",{1000},cancellation());
        QStringList names;
        for (const auto& row:listed.rows) names<<row.value(0).toString();
        return names;
    }
    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        native::Collector collector(limits);
        auto& result=collector.result;
        try {
            native::validate(sql,sql::Dialect::Tdengine,definitionMode_);
            if (cancel->load()) { result.cancelled=true; return result; }
            std::unique_ptr<NativeTdApi::Handle,NativeTdApi::Close> response(
                api_.query(connection_.get(),sql.toUtf8().constData()),api_.free);
            if (!response) {
                result.executionUnknown=true;
                fail(QString::fromUtf8(api_.error(nullptr)));
            }
            if (cancel->load()) {
                result.executionUnknown=true;
                api_.stop(response.get());
            } else {
                if (api_.code(response.get())) fail(QString::fromUtf8(api_.error(response.get())));
                if (readRows(response.get(),collector,cancel)) api_.stop(response.get());
            }
        } catch (const std::exception& error) {
            if (!cancel->load()) result.error=QString::fromUtf8(error.what());
        }
        result.cancelled=cancel->load();
        return result;
    }
private:
    bool readRows(NativeTdApi::Handle* response,native::Collector& collector,const Cancellation& cancel) {
        auto& result=collector.result;
        const auto count=api_.count(response);
        if (count<0 || count>4096) fail("TDengine 查询列数超过限制");
        if (!count) { result.affectedRows=api_.affected(response); return false; }
        const auto fields=api_.fields(response);
        if (!fields) fail("TDengine 缺少原生结果列");
        for (int column=0;column<count;++column) {
            const auto& field=fields[column];
            result.columns<<QString::fromUtf8(field.name,int(strnlen(field.name,sizeof(field.name))));
            result.columnTypes<<QString::fromUtf8(api_.type(field.type));
        }
        const auto precision=api_.precision(response);
        while (!cancel->load()) {
            const auto row=api_.fetch(response);
            if (!row) {
                if (api_.code(response)) fail(QString::fromUtf8(api_.error(response)));
                return false;
            }
            const auto lengths=api_.lengths(response);
            if (!lengths) fail("TDengine 缺少原生单元格长度");
            QVector<QVariant> values;
            values.reserve(count);
            for (int column=0;column<count;++column)
                values<<readCell(uint8_t(fields[column].type),row[column],lengths[column],precision,collector);
            if (!collector.add(std::move(values))) return true;
            if (preview_ && result.rows.size()%100==0) preview_(result);
        }
        return true;
    }
};
}

std::unique_ptr<Database> connectTdengine(const ConnectionProfile &profile) {
    if (tdengineNativeClient(profile.tdWsLibrary))
        return std::make_unique<NativeTdDatabase>(profile);
    return std::make_unique<TdDatabase>(profile);
}
}
