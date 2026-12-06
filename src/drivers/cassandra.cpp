#include "navidog/catalog.hpp"
#include "navidog/database.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/cql_values.hpp"
#include "collector.hpp"
#include <cassandra.h>
#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QTimeZone>

namespace navidog {
namespace {
using native::fail;

template<typename T,auto destroy>
using Handle = std::unique_ptr<T,decltype(destroy)>;
using Cluster = Handle<CassCluster,cass_cluster_free>;
using Session = Handle<CassSession,cass_session_free>;
using Future = Handle<CassFuture,cass_future_free>;
using Statement = Handle<CassStatement,cass_statement_free>;
using Result = Handle<const CassResult,cass_result_free>;
using Prepared = Handle<const CassPrepared,cass_prepared_free>;
using Iterator = Handle<CassIterator,cass_iterator_free>;
using Ssl = Handle<CassSsl,cass_ssl_free>;
using RetryPolicy = Handle<CassRetryPolicy,cass_retry_policy_free>;

bool isSingleCqlBatch(const QByteArray& text, sql::Dialect dialect) {
    if (!text.trimmed().startsWith("BEGIN BATCH ") || text.contains('\0')) return false;
    auto parsed = sql::lex(std::string_view(text.constData(), size_t(text.size())), dialect);
    if (!parsed.diagnostics.empty()) return false;
    auto& tokens = parsed.tokens;
    tokens.erase(std::remove_if(tokens.begin(), tokens.end(),
        [](const sql::Token& token) { return token.kind == sql::TokenKind::Comment; }), tokens.end());
    const auto word = [&](size_t index, const char* name) {
        const auto& token = tokens[index];
        return token.kind == sql::TokenKind::Word &&
            text.mid(qsizetype(token.begin), qsizetype(token.end - token.begin)).compare(name, Qt::CaseInsensitive) == 0;
    };
    const auto separator = [&](size_t index) {
        return tokens[index].kind == sql::TokenKind::Symbol && text.at(qsizetype(tokens[index].begin)) == ';';
    };
    if (tokens.size() < 6 || !word(0, "BEGIN") || !word(1, "BATCH")) return false;
    const auto end = tokens.size() - (separator(tokens.size()-1) ? 3 : 2);
    if (!word(end, "APPLY") || !word(end+1, "BATCH")) return false;
    bool atStart = true;
    for (size_t i = 2; i < end; ++i) {
        if (atStart && !word(i, "UPDATE") && !word(i, "DELETE") && !word(i, "INSERT")) return false;
        if (word(i, "APPLY")) return false;
        atStart = separator(i);
    }
    return true; // CQL prepares the entire request as a single server-side mutation.
}


void check(CassError error) {
    if (error != CASS_OK) fail(QString::fromLatin1(cass_error_desc(error)));
}
struct CqlServerError : std::runtime_error {
    CassError code;
    CqlServerError(CassError error, const QString& message)
        : std::runtime_error(message.toStdString()), code(error) {}
};

void check(CassFuture *future) {
    const auto code = cass_future_error_code(future);
    if (code == CASS_OK) return;
    const char *message = nullptr;
    size_t length = 0;
    cass_future_error_message(future,&message,&length);
    throw CqlServerError(code, QString::fromUtf8(message, qsizetype(qMin(length, size_t(2048)))));
}
bool wait(CassFuture *future,const Cancellation &token) {
    while (!token || !token->load()) {
        if (cass_future_wait_timed(future,25'000)) return true;
    }
    return false;
}
CassConsistency consistency(const QString &name) {
    if (name.isEmpty() || name == "LOCAL_ONE") return CASS_CONSISTENCY_LOCAL_ONE;
    if (name == "ONE") return CASS_CONSISTENCY_ONE;
    if (name == "QUORUM") return CASS_CONSISTENCY_QUORUM;
    if (name == "LOCAL_QUORUM") return CASS_CONSISTENCY_LOCAL_QUORUM;
    if (name == "ALL") return CASS_CONSISTENCY_ALL;
    fail("Cassandra 一致性级别无效");
}
QString bounded(QString text,native::Collector &out) {
    const auto max = qMax(1,out.limits.maxCellBytes / 2);
    if (text.size() <= max) return text;
    out.result.cellTruncated = true;
    auto length = max - 1;
    if (length && text.at(length - 1).isHighSurrogate()) --length;
    return text.left(length) + QChar(0x2026);
}
QString stringValue(const char *data,size_t size,native::Collector &out) {
    if (size > size_t(out.limits.maxCellBytes)) out.result.cellTruncated = true;
    return QString::fromUtf8(data,qsizetype(qMin(size,size_t(out.limits.maxCellBytes))));
}
QString preciseDecimal(const cass_byte_t *bytes,size_t length,int scale,native::Collector &out) {
    if (!length) return "0";
    if (length > 512 || qint64(scale) > 4096 || qint64(scale) < -4096) {
        out.result.cellTruncated = true;
        return QStringLiteral("…");
    }
    const bool negative = bytes[0] & 0x80;
    QByteArray magnitude(reinterpret_cast<const char *>(bytes),qsizetype(length));
    if (negative) {
        unsigned carry = 1;
        for (qsizetype i = magnitude.size(); i > 0; --i) {
            const auto digit = ((~quint8(magnitude[i - 1])) & 255u) + carry;
            magnitude[i - 1] = char(digit & 255u);
            carry = digit >> 8;
        }
    }
    // CQL varint and decimal use a signed two's-complement big-endian integer.
    QVector<quint32> chunks{0};
    constexpr quint32 base = 1'000'000'000;
    for (const auto byte : magnitude) {
        quint64 carry = quint8(byte);
        for (auto &chunk : chunks) {
            const auto digit = quint64(chunk) * 256 + carry;
            chunk = quint32(digit % base);
            carry = digit / base;
        }
        if (carry) chunks << quint32(carry);
    }
    QString text = QString::number(chunks.back());
    for (auto i = chunks.size() - 1; i > 0; --i)
        text += QString::number(chunks[i - 1]).rightJustified(9,'0');
    if (scale > 0) {
        text = text.rightJustified(scale + 1,'0');
        text.insert(text.size() - scale,'.');
    } else if (scale < 0) {
        text += QString(-scale,'0');
    }
    return negative ? '-' + text : text;
}

QVariant value(const CassValue *,native::Collector &,int depth=0);
QString typeName(CassValueType type);
QString collection(const CassValue *item,CassValueType type,native::Collector &out,int depth) {
    if (depth >= 8) { out.result.cellTruncated = true; return QStringLiteral("…"); }
    const bool map = type == CASS_VALUE_TYPE_MAP;
    const bool udt = type == CASS_VALUE_TYPE_UDT;
    auto *raw = map ? cass_iterator_from_map(item) : udt ? cass_iterator_fields_from_user_type(item)
        : type == CASS_VALUE_TYPE_TUPLE ? cass_iterator_from_tuple(item) : cass_iterator_from_collection(item);
    Iterator entries(raw,cass_iterator_free);
    const bool braces = map || udt || type == CASS_VALUE_TYPE_SET;
    const bool tuple = type == CASS_VALUE_TYPE_TUPLE;
    QString text = braces ? "{" : tuple ? "(" : "[";
    const auto format = [&](const CassValue* entry) {
        const bool previous=out.result.cellTruncated;
        out.result.cellTruncated=false;
        const auto decoded=value(entry,out,depth+1);
        const bool truncated=out.result.cellTruncated;
        out.result.cellTruncated=previous || truncated;
        if (truncated) return QStringLiteral("…");
        if (!decoded.isValid() || decoded.isNull()) return QStringLiteral("null");
        try {
            return cqlValueSql(decoded,typeName(cass_value_type(entry)));
        } catch (const std::exception&) {
            out.result.cellTruncated = true;
            return QStringLiteral("…");
        }
    };
    while (entries && cass_iterator_next(entries.get())) {
        if (text.size() > 1) text += ", ";
        if (map) text += format(cass_iterator_get_map_key(entries.get())) + ": ";
        if (udt) {
            const char *name = nullptr;
            size_t length = 0;
            check(cass_iterator_get_user_type_field_name(entries.get(),&name,&length));
            text += quoteIdentifier(stringValue(name,length,out),DatabaseKind::Cassandra) + ": ";
        }
        const auto *entry = map ? cass_iterator_get_map_value(entries.get()) : udt ?
            cass_iterator_get_user_type_field_value(entries.get()) : cass_iterator_get_value(entries.get());
        text += format(entry);
        if (text.toUtf8().size()>=out.limits.maxCellBytes) {
            out.result.cellTruncated = true;
            return bounded(text,out);
        }
    }
    return bounded(text + (braces ? '}' : tuple ? ')' : ']'),out);
}
QVariant value(const CassValue *item,native::Collector &out,int depth) {
    if (!item || cass_value_is_null(item)) return {};
    const auto type = cass_value_type(item);
    const char *text = nullptr;
    const cass_byte_t *bytes = nullptr;
    size_t length = 0;
    cass_int64_t large = 0;
    switch (type) {
    case CASS_VALUE_TYPE_ASCII: case CASS_VALUE_TYPE_VARCHAR:
    case CASS_VALUE_TYPE_TEXT:
        check(cass_value_get_string(item,&text,&length));
        return bounded(stringValue(text,length,out),out);
    case CASS_VALUE_TYPE_BOOLEAN: {
        cass_bool_t bit = cass_false; check(cass_value_get_bool(item,&bit)); return bit == cass_true;
    }
    case CASS_VALUE_TYPE_TINY_INT: {
        cass_int8_t n = 0; check(cass_value_get_int8(item,&n)); return int(n);
    }
    case CASS_VALUE_TYPE_SMALL_INT: {
        cass_int16_t n = 0; check(cass_value_get_int16(item,&n)); return int(n);
    }
    case CASS_VALUE_TYPE_INT: {
        cass_int32_t n = 0; check(cass_value_get_int32(item,&n)); return int(n);
    }
    case CASS_VALUE_TYPE_BIGINT: case CASS_VALUE_TYPE_COUNTER:
        check(cass_value_get_int64(item,&large)); return QVariant::fromValue<qlonglong>(large);
    case CASS_VALUE_TYPE_DOUBLE: {
        cass_double_t n = 0; check(cass_value_get_double(item,&n)); return double(n);
    }
    case CASS_VALUE_TYPE_FLOAT: {
        cass_float_t n = 0; check(cass_value_get_float(item,&n)); return double(n);
    }
    case CASS_VALUE_TYPE_DATE: {
        cass_uint32_t days = 0; check(cass_value_get_uint32(item,&days));
        return QDate(1970,1,1).addDays(qint64(days) - (qint64(1) << 31)).toString(Qt::ISODate);
    }
    case CASS_VALUE_TYPE_TIME:
        check(cass_value_get_int64(item,&large));
        return QTime::fromMSecsSinceStartOfDay(int(large / 1'000'000)).toString("HH:mm:ss") + '.' +
            QString::number(large % 1'000'000'000).rightJustified(9,'0');
    case CASS_VALUE_TYPE_TIMESTAMP:
        check(cass_value_get_int64(item,&large));
        return QDateTime::fromMSecsSinceEpoch(large,QTimeZone::utc()).toString("yyyy-MM-dd'T'HH:mm:ss.zzz'Z'");
    case CASS_VALUE_TYPE_UUID: case CASS_VALUE_TYPE_TIMEUUID: {
        CassUuid uuid{}; char output[CASS_UUID_STRING_LENGTH]{};
        check(cass_value_get_uuid(item,&uuid)); cass_uuid_string(uuid,output); return QString::fromLatin1(output);
    }
    case CASS_VALUE_TYPE_INET: {
        CassInet address{}; char output[CASS_INET_STRING_LENGTH]{};
        check(cass_value_get_inet(item,&address)); cass_inet_string(address,output); return QString::fromLatin1(output);
    }
    case CASS_VALUE_TYPE_DECIMAL: {
        cass_int32_t scale = 0; check(cass_value_get_decimal(item,&bytes,&length,&scale));
        return bounded(preciseDecimal(bytes,length,scale,out),out);
    }
    case CASS_VALUE_TYPE_VARINT:
        check(cass_value_get_bytes(item,&bytes,&length)); return bounded(preciseDecimal(bytes,length,0,out),out);
    case CASS_VALUE_TYPE_LIST: case CASS_VALUE_TYPE_SET: case CASS_VALUE_TYPE_MAP:
    case CASS_VALUE_TYPE_TUPLE: case CASS_VALUE_TYPE_UDT:
        return collection(item,type,out,depth);
    case CASS_VALUE_TYPE_DURATION: {
        cass_int32_t months = 0, days = 0;
        check(cass_value_get_duration(item,&months,&days,&large));
        const auto magnitude=[](qint64 part) {
            const auto text=QString::number(part);
            return part<0 ? text.mid(1) : text;
        };
        return QString("%1%2mo%3d%4ns").arg(months<0 || days<0 || large<0 ? "-" : "",
            magnitude(months),magnitude(days),magnitude(large));
    }
    default:
        check(cass_value_get_bytes(item,&bytes,&length));
        if (length > size_t(out.limits.maxCellBytes)) out.result.cellTruncated = true;
        return QByteArray(reinterpret_cast<const char *>(bytes),qsizetype(qMin(length,size_t(out.limits.maxCellBytes))));
    }
}

qint64 timestampParameter(const QVariant& value) {
    const auto text = value.toString();
    bool integer = false;
    const auto milliseconds = text.toLongLong(&integer);
    if (integer) return milliseconds;

    const auto time = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!time.isValid() || time.timeSpec() == Qt::LocalTime)
        fail("CQL 时间戳需要 ISO 8601 时区或 Unix 毫秒值。");
    const auto fraction = text.indexOf('.');
    if (fraction >= 0) {
        auto end = fraction + 1;
        while (end < text.size() && text.at(end).isDigit()) ++end;
        if (end - fraction > 4) fail("CQL 时间戳最多支持三位小数秒。");
    }
    return time.toMSecsSinceEpoch();
}

qint64 timeParameter(const QString& text) {
    constexpr qint64 nanosPerDay = 86'400'000'000'000;
    bool integer = false;
    const auto nanoseconds = text.toLongLong(&integer);
    if (integer && nanoseconds >= 0 && nanoseconds < nanosPerDay) return nanoseconds;
    static const QRegularExpression pattern(R"(^(\d{2}:\d{2}:\d{2})(?:\.(\d{1,9}))?$)");
    const auto match = pattern.match(text);
    const auto time = QTime::fromString(match.captured(1), "HH:mm:ss");
    if (!time.isValid()) fail("CQL 时间需要 HH:mm:ss[.nnnnnnnnn] 或当天纳秒值。");
    const auto fraction = match.captured(2).leftJustified(9, '0').toLongLong();
    return qint64(time.msecsSinceStartOfDay()) * 1'000'000 + fraction;
}

void bind(CassStatement *stmt,const CassPrepared *prepared,size_t index,const QVariant &value) {
    if (!value.isValid() || value.isNull()) { check(cass_statement_bind_null(stmt,index)); return; }
    const auto *type = cass_prepared_parameter_data_type(prepared,index);
    if (!type) fail("CQL 参数数量和占位符不一致");
    const auto integral = [&](qint64 min,qint64 max) {
        bool valid = false;
        const auto number = value.toString().toLongLong(&valid);
        if (!valid || number < min || number > max) fail("CQL 整数参数超出列类型范围");
        return number;
    };
    switch (cass_data_type_type(type)) {
    case CASS_VALUE_TYPE_TINY_INT:
        check(cass_statement_bind_int8(stmt,index,cass_int8_t(integral(-128,127))));
        return;
    case CASS_VALUE_TYPE_SMALL_INT:
        check(cass_statement_bind_int16(stmt,index,cass_int16_t(integral(-32768,32767))));
        return;
    case CASS_VALUE_TYPE_INT:
        check(cass_statement_bind_int32(stmt,index,cass_int32_t(integral(INT32_MIN,INT32_MAX))));
        return;
    case CASS_VALUE_TYPE_BIGINT: case CASS_VALUE_TYPE_COUNTER:
        check(cass_statement_bind_int64(stmt,index,integral(INT64_MIN,INT64_MAX)));
        return;
    case CASS_VALUE_TYPE_DATE: {
        const auto date = QDate::fromString(value.toString(), Qt::ISODate);
        if (!date.isValid()) fail("CQL 日期需要 YYYY-MM-DD。");
        const auto days = QDate(1970,1,1).daysTo(date) + (qint64(1) << 31);
        if (days < 0 || days > UINT32_MAX) fail("CQL 日期超出列类型范围。");
        check(cass_statement_bind_uint32(stmt,index,cass_uint32_t(days)));
        return;
    }
    case CASS_VALUE_TYPE_TIME:
        check(cass_statement_bind_int64(stmt,index,timeParameter(value.toString())));
        return;
    case CASS_VALUE_TYPE_TIMESTAMP:
        check(cass_statement_bind_int64(stmt,index,timestampParameter(value)));
        return;
    case CASS_VALUE_TYPE_INET: {
        const auto text = value.toString().toUtf8();
        CassInet address{};
        check(cass_inet_from_string_n(text.constData(),size_t(text.size()),&address));
        check(cass_statement_bind_inet(stmt,index,address));
        return;
    }
    case CASS_VALUE_TYPE_BOOLEAN:
        if (value.userType() != QMetaType::Bool) fail("CQL 布尔参数需要选择布尔类型");
        check(cass_statement_bind_bool(stmt,index,value.toBool() ? cass_true : cass_false));
        return;
    case CASS_VALUE_TYPE_FLOAT: case CASS_VALUE_TYPE_DOUBLE: {
        bool valid = false;
        const auto number = value.toDouble(&valid);
        if (!valid) fail("CQL 浮点参数格式无效");
        check(cass_data_type_type(type) == CASS_VALUE_TYPE_FLOAT ?
            cass_statement_bind_float(stmt,index,float(number)) : cass_statement_bind_double(stmt,index,number));
        return;
    }
    case CASS_VALUE_TYPE_UUID: case CASS_VALUE_TYPE_TIMEUUID: {
        const auto text = value.toString().toLatin1();
        CassUuid id{};
        check(cass_uuid_from_string_n(text.constData(),size_t(text.size()),&id));
        check(cass_statement_bind_uuid(stmt,index,id));
        return;
    }
    case CASS_VALUE_TYPE_BLOB: {
        if (value.userType() != QMetaType::QByteArray) fail("CQL BLOB 参数需要选择二进制类型");
        const auto bytes = value.toByteArray();
        check(cass_statement_bind_bytes(stmt,index,reinterpret_cast<const cass_byte_t *>(bytes.constData()),size_t(bytes.size())));
        return;
    }
    case CASS_VALUE_TYPE_TEXT: case CASS_VALUE_TYPE_VARCHAR: case CASS_VALUE_TYPE_ASCII: {
        const auto text = value.toString().toUtf8();
        check(cass_statement_bind_string_n(stmt,index,text.constData(),size_t(text.size())));
        return;
    }
    default:
        fail("此 CQL 类型尚未提供绑定，请在语句中填写 CQL 字面量");
    }
}

QString typeName(CassValueType type) {
    if (type==CASS_VALUE_TYPE_UDT) return "udt";
    if (type==CASS_VALUE_TYPE_CUSTOM) return "custom";
    switch (type) {
#define NAVIDOG_CQL_TYPE(kind, code, name, vendor) case kind: return QStringLiteral(name);
        CASS_VALUE_TYPE_MAPPING(NAVIDOG_CQL_TYPE)
#undef NAVIDOG_CQL_TYPE
    default: return {};
    }
}

class CassandraDatabase final : public Database {
public:
    explicit CassandraDatabase(const ConnectionProfile &p)
        : session_(cass_session_new(),cass_session_free), consistency_(consistency(p.cassandraConsistency)) {
        Cluster cluster(cass_cluster_new(),cass_cluster_free);
        RetryPolicy retry(cass_retry_policy_fallthrough_new(),cass_retry_policy_free);
        auto endpoint = (p.transportHost.isEmpty() ? p.host : p.transportHost).toUtf8();
        if (endpoint.startsWith('[') && endpoint.endsWith(']')) endpoint = endpoint.mid(1,endpoint.size()-2);
        check(cass_cluster_set_contact_points_n(cluster.get(),endpoint.constData(),size_t(endpoint.size())));
        check(cass_cluster_set_port(cluster.get(),p.transportPort ? p.transportPort : p.port));
        cass_cluster_set_connect_timeout(cluster.get(),1000u * unsigned(p.advanced.connectTimeout));
        cass_cluster_set_resolve_timeout(cluster.get(),1000u * unsigned(p.advanced.connectTimeout));
        cass_cluster_set_request_timeout(cluster.get(),1000u * unsigned(p.advanced.readTimeout > 0 ? p.advanced.readTimeout : 30));
        cass_cluster_set_monitor_reporting_interval(cluster.get(),0);
        cass_cluster_set_retry_policy(cluster.get(),retry.get());
        cass_cluster_set_use_schema(cluster.get(),cass_false);
        if (p.ssh.enabled)
            cass_cluster_set_whitelist_filtering_n(cluster.get(),endpoint.constData(),size_t(endpoint.size()));
        if (!p.user.isEmpty()) {
            const auto user = p.user.toUtf8(), secret = p.password.toUtf8();
            cass_cluster_set_credentials_n(cluster.get(),user.constData(),size_t(user.size()),secret.constData(),size_t(secret.size()));
        }
        if (p.tls) {
            QFile file(p.ssl.caFile);
            if (!file.open(QIODevice::ReadOnly) || file.size() > 1024*1024) fail("无法读取 Cassandra CA 文件");
            const auto certificates = file.readAll();
            Ssl ssl(cass_ssl_new(),cass_ssl_free);
            check(cass_ssl_add_trusted_cert_n(ssl.get(),certificates.constData(),size_t(certificates.size())));
            check(cass_ssl_set_min_protocol_version(ssl.get(),CASS_SSL_VERSION_TLS1_2));
            cass_ssl_set_verify_flags(ssl.get(),CASS_SSL_VERIFY_PEER_CERT | CASS_SSL_VERIFY_PEER_IDENTITY);
            cass_cluster_set_ssl(cluster.get(),ssl.get());
        }
        Future connected(cass_session_connect(session_.get(),cluster.get()),cass_future_free);
        check(connected.get());
        if (!p.database.isEmpty()) setQuerySchema(p.database,cancellation());
        const bool scylla = p.driver == DatabaseKind::ScyllaDb;
        try {
            const auto version = execute(scylla ? "SELECT version FROM system.versions" :
                                                 "SELECT release_version FROM system.local",{1,4096,256},cancellation());
            version_ = version.rows.value(0).value(0).toString();
        } catch (const CqlServerError& error) {
            // ScyllaDB permits ordinary roles to connect without SELECT on system.versions.
            if (scylla && error.code == CASS_ERROR_SERVER_UNAUTHORIZED) return;
            throw;
        }
        if (version_.isEmpty())
            fail(scylla ? "ScyllaDB 未返回服务版本" : "Cassandra 未返回服务版本");
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QString serverVersion() override { return version_; }
    void setQuerySchema(const QString &schema,const Cancellation &token) override {
        const auto result = execute("USE " + quoteIdentifier(schema,DatabaseKind::Cassandra),{},token);
        if (result.cancelled) fail("CQL keyspace 切换已取消");
        keyspace_ = schema;
    }
    QStringList tables() override {
        if (keyspace_.isEmpty()) return {};
        const auto result = executeBound("SELECT table_name FROM system_schema.tables WHERE keyspace_name=?",
                                         {keyspace_},{10000,8*1024*1024,1024},cancellation());
        QStringList names;
        for (const auto &row : result.rows) names << row.value(0).toString();
        return names;
    }
    QueryResult execute(const QString &query,QueryLimits limits,const Cancellation &token) override {
        return executeBound(query,{},limits,token);
    }
    QueryResult executeBound(const QString &query,const QVector<QVariant> &params,
                             QueryLimits limits,const Cancellation &token) override {
        QByteArray ignored;
        return executePaged(query, params, limits, token, nullptr, ignored);
    }
    CqlPage readCqlPage(const QString& query, const QVector<QVariant>& params, const QByteArray& state,
                        QueryLimits limits, const Cancellation& token) override {
        if (limits.maxRows < 1 || limits.maxRows > 1000 || state.size() > 65536)
            fail("CQL 分页参数超出限制");
        CqlPage page;
        page.result = executePaged(query, params, limits, token, &state, page.nextState);
        return page;
    }
private:
    QueryResult executePaged(const QString &query, const QVector<QVariant> &params, QueryLimits limits,
                             const Cancellation &token, const QByteArray* firstState, QByteArray& nextState) {
        native::Collector out(limits);
        if (token && token->load()) { out.result.cancelled=true; return out.result; }
        if (query.size() > 1024*1024 || params.size() > 65535) fail("CQL 语句或参数数量超出限制");
        const auto dialect = scriptDialect(DatabaseKind::Cassandra);
        const auto text = query.toUtf8();
        if (!isSingleCqlBatch(text, dialect)) native::validate(query, dialect);
        Statement stmt(nullptr,cass_statement_free);
        if (params.isEmpty()) {
            stmt.reset(cass_statement_new_n(text.constData(),size_t(text.size()),0));
        } else {
            Future future(cass_session_prepare_n(session_.get(),text.constData(),size_t(text.size())),cass_future_free);
            if (!wait(future.get(),token)) { out.result.cancelled=true; return out.result; }
            check(future.get());
            Prepared prepared(cass_future_get_prepared(future.get()),cass_prepared_free);
            stmt.reset(cass_prepared_bind(prepared.get()));
            qsizetype bytes = 0;
            for (qsizetype i = 0; i < params.size(); ++i) {
                bytes += params[i].userType() == QMetaType::QByteArray ? params[i].toByteArray().size() : params[i].toString().size()*2;
                if (bytes > 16*1024*1024) fail("CQL 参数超出大小限制");
                bind(stmt.get(),prepared.get(),size_t(i),params[i]);
            }
        }
        check(cass_statement_set_consistency(stmt.get(),consistency_));
        check(cass_statement_set_paging_size(stmt.get(), firstState ? limits.maxRows : qMin(128,limits.maxRows + 1)));
        if (firstState && !firstState->isEmpty())
            check(cass_statement_set_paging_state_token(stmt.get(), firstState->constData(), size_t(firstState->size())));
        for (;;) {
            if (token && token->load()) { out.result.cancelled=true; return out.result; }
            Future future(cass_session_execute(session_.get(),stmt.get()),cass_future_free);
            if (!wait(future.get(),token)) { out.result.cancelled=true; return out.result; }
            check(future.get());
            Result page(cass_future_get_result(future.get()),cass_result_free);
            const auto columns = cass_result_column_count(page.get());
            if (columns > 1024) fail("CQL 结果列数超出限制");
            if (out.result.columns.isEmpty()) {
                for (size_t i = 0; i < columns; ++i) {
                    const char *name = nullptr;
                    size_t length = 0;
                    check(cass_result_column_name(page.get(),i,&name,&length));
                    out.result.columns << stringValue(name,qMin(length,size_t(512)),out);
                    out.result.columnTypes << typeName(cass_result_column_type(page.get(),i));
                }
            }
            Iterator rows(cass_iterator_from_result(page.get()),cass_iterator_free);
            while (cass_iterator_next(rows.get())) {
                if (token && token->load()) { out.result.cancelled=true; return out.result; }
                if (out.result.rows.size() >= limits.maxRows) { out.result.truncated=true; return out.result; }
                const auto *row = cass_iterator_get_row(rows.get());
                QVector<QVariant> values;
                values.reserve(qsizetype(columns));
                for (size_t i = 0; i < columns; ++i) values << value(cass_row_get_column(row,i),out);
                if (!out.add(std::move(values))) return out.result;
            }
            if (!cass_result_has_more_pages(page.get())) return out.result;
            if (!firstState && out.result.rows.size() >= limits.maxRows) { out.result.truncated=true; return out.result; }
            const char *paging = nullptr;
            size_t size = 0;
            check(cass_result_paging_state_token(page.get(),&paging,&size));
            if (firstState) {
                if (!size || size > 65536) fail("服务器返回无效的 CQL 分页状态");
                nextState = QByteArray(paging, qsizetype(size));
                return out.result;
            }
            check(cass_statement_set_paging_state_token(stmt.get(),paging,size));
        }
    }
    Session session_;
    CassConsistency consistency_;
    QString keyspace_,version_;
};
}

std::unique_ptr<Database> connectCassandra(const ConnectionProfile &profile) {
    return std::make_unique<CassandraDatabase>(profile);
}
}
