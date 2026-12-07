#include "quesail/database.hpp"
#include "cancel_watch.hpp"
#include "collector.hpp"
#include <algorithm>
#include <cstring>
#include <vector>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include QUESAIL_OCEANBASE_MYSQL_HEADER
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

namespace quesail {
namespace {
QString libraryPath() {
    const QDir application(QCoreApplication::applicationDirPath());
    const auto name = QStringLiteral(QUESAIL_OCEANBASE_LIBRARY_NAME);
#ifdef Q_OS_MAC
    const auto bundled = application.filePath("../Frameworks/" + name);
    if (QFileInfo::exists(bundled)) return bundled;
#endif
    return application.filePath(name);
}

// Connector/C and libmysqlclient export identical C symbols with different
// ABI layouts. Resolve every call from this library's handle.
class Client {
    QLibrary library_{libraryPath()};
    template <class Function>
    Function symbol(const char* name) {
        const auto address = library_.resolve(name);
        if (!address) native::fail(QString("OceanBase Connector/C 缺少 %1：%2")
                                    .arg(QString::fromLatin1(name), library_.errorString()));
        return reinterpret_cast<Function>(address);
    }
public:
#define OB_LOAD(name) decltype(&::name) name = symbol<decltype(&::name)>(#name)
    OB_LOAD(mysql_server_init);
    OB_LOAD(mysql_server_end);
    OB_LOAD(mysql_init);
    OB_LOAD(mysql_close);
    OB_LOAD(mysql_options);
    OB_LOAD(mysql_real_connect);
    OB_LOAD(mysql_real_query);
    OB_LOAD(mysql_errno);
    OB_LOAD(mysql_error);
    OB_LOAD(mysql_get_socket);
    OB_LOAD(mysql_get_ssl_cipher);
    OB_LOAD(mysql_use_result);
    OB_LOAD(mysql_free_result);
    OB_LOAD(mysql_fetch_row);
    OB_LOAD(mysql_fetch_lengths);
    OB_LOAD(mysql_fetch_fields);
    OB_LOAD(mysql_num_fields);
    OB_LOAD(mysql_affected_rows);
    OB_LOAD(mysql_field_count);
    OB_LOAD(mysql_next_result);
    OB_LOAD(mysql_autocommit);
    OB_LOAD(mysql_stmt_init);
    OB_LOAD(mysql_stmt_prepare);
    OB_LOAD(mysql_stmt_param_count);
    OB_LOAD(mysql_stmt_bind_param);
    OB_LOAD(mysql_stmt_execute);
    OB_LOAD(mysql_stmt_result_metadata);
    OB_LOAD(mysql_stmt_field_count);
    OB_LOAD(mysql_stmt_affected_rows);
    OB_LOAD(mysql_stmt_bind_result);
    OB_LOAD(mysql_stmt_fetch);
    OB_LOAD(mysql_stmt_fetch_column);
    OB_LOAD(mysql_stmt_free_result);
    OB_LOAD(mysql_stmt_next_result);
    OB_LOAD(mysql_stmt_errno);
    OB_LOAD(mysql_stmt_error);
    OB_LOAD(mysql_stmt_close);
    OB_LOAD(get_ob_lob_payload_data_len);
    OB_LOAD(stmt_get_data_from_lobv2);
#undef OB_LOAD

    Client() {
        if (mysql_server_init(0, nullptr, nullptr))
            native::fail("OceanBase Connector/C 初始化失败");
    }
    ~Client() { mysql_server_end(); }
};

constexpr auto oracle = sql::Dialect::Oracle;
bool binaryField(const MYSQL_FIELD& field) {
    return field.type == MYSQL_TYPE_OB_RAW || field.type == MYSQL_TYPE_BIT || field.type == MYSQL_TYPE_ORA_BLOB ||
        (field.charsetnr == 63 && (field.type == MYSQL_TYPE_BLOB || field.type == MYSQL_TYPE_TINY_BLOB ||
         field.type == MYSQL_TYPE_MEDIUM_BLOB || field.type == MYSQL_TYPE_LONG_BLOB ||
         field.type == MYSQL_TYPE_VARCHAR || field.type == MYSQL_TYPE_VAR_STRING || field.type == MYSQL_TYPE_STRING));
}

QString columnType(const MYSQL_FIELD& field) {
    switch (field.type) {
    case MYSQL_TYPE_DECIMAL: case MYSQL_TYPE_NEWDECIMAL: return "NUMBER";
    case MYSQL_TYPE_FLOAT: return "BINARY_FLOAT";
    case MYSQL_TYPE_DOUBLE: return "BINARY_DOUBLE";
    case MYSQL_TYPE_OB_NUMBER_FLOAT: return "FLOAT";
    case MYSQL_TYPE_TINY: case MYSQL_TYPE_SHORT: case MYSQL_TYPE_LONG:
    case MYSQL_TYPE_LONGLONG: case MYSQL_TYPE_INT24: return "INTEGER";
    case MYSQL_TYPE_OB_RAW: return "RAW";
    case MYSQL_TYPE_OB_NCHAR: return "NCHAR";
    case MYSQL_TYPE_OB_NVARCHAR2: return "NVARCHAR2";
    case MYSQL_TYPE_OB_TIMESTAMP_WITH_TIME_ZONE: return "TIMESTAMP WITH TIME ZONE";
    case MYSQL_TYPE_OB_TIMESTAMP_WITH_LOCAL_TIME_ZONE: return "TIMESTAMP WITH LOCAL TIME ZONE";
    case MYSQL_TYPE_OB_TIMESTAMP_NANO: case MYSQL_TYPE_TIMESTAMP: return "TIMESTAMP";
    case MYSQL_TYPE_DATE: case MYSQL_TYPE_DATETIME: return "DATE";
    case MYSQL_TYPE_OB_INTERVAL_YM: return "INTERVAL YEAR TO MONTH";
    case MYSQL_TYPE_OB_INTERVAL_DS: return "INTERVAL DAY TO SECOND";
    case MYSQL_TYPE_OB_UROWID: return "UROWID";
    case MYSQL_TYPE_ORA_BLOB: return "BLOB";
    case MYSQL_TYPE_ORA_CLOB: return "CLOB";
    case MYSQL_TYPE_BLOB: case MYSQL_TYPE_TINY_BLOB: case MYSQL_TYPE_MEDIUM_BLOB: case MYSQL_TYPE_LONG_BLOB:
        return binaryField(field) ? QString("BLOB") : QString("CLOB");
    case MYSQL_TYPE_VARCHAR: case MYSQL_TYPE_VAR_STRING: return binaryField(field) ? QString("RAW") : QString("VARCHAR2");
    case MYSQL_TYPE_STRING: return binaryField(field) ? QString("RAW") : QString("CHAR");
    default: return {};
    }
}

QByteArray preparedSql(const QString& statement, bool definitionMode) {
    native::validate(statement, oracle, definitionMode);
    auto bytes = statement.toUtf8();
    if (!definitionMode) {
        const auto tokens = sql::lex(bytes.toStdString(), oracle).tokens;
        const auto last = std::find_if(tokens.rbegin(), tokens.rend(),
            [](const auto& token) { return token.kind != sql::TokenKind::Comment; });
        if (last != tokens.rend() && last->end == last->begin + 1 &&
                bytes[int(last->begin)] == ';')
            bytes.remove(int(last->begin), 1);
    }
    return bytes;
}

class OceanBaseOracleDatabase final : public Database {
    Client& api_;
    MYSQL* connection_ = nullptr;
    bool broken_ = false;
    QString version_;

    [[noreturn]] void raiseError() {
        const auto code = api_.mysql_errno(connection_);
        broken_ |= code == 2006 || code == 2013 || code == 2014 || code == 2055;
        const auto message = QString::fromUtf8(api_.mysql_error(connection_));
        native::fail(message.isEmpty() ? "OceanBase Connector/C 未返回错误详情" : message);
    }

    void checkStatement(MYSQL_STMT* statement, int result) {
        if (!result) return;
        const auto code = api_.mysql_stmt_errno(statement);
        broken_ |= code == 2006 || code == 2013 || code == 2014 || code == 2055;
        const auto message = QString::fromUtf8(api_.mysql_stmt_error(statement));
        native::fail(message.isEmpty() ? "OceanBase 预编译语句未返回错误详情" : message);
    }

    void configure(const ConnectionProfile& profile) {
        const auto option = [&](mysql_option key, const void* value) {
            if (api_.mysql_options(connection_, key, value)) raiseError();
        };
        const auto stringOption = [&](mysql_option key, const QString& value) {
            if (!value.isEmpty()) option(key, value.toUtf8().constData());
        };
        const unsigned int connectTimeout = unsigned(profile.advanced.connectTimeout);
        const unsigned int readTimeout = unsigned(profile.advanced.readTimeout);
        const unsigned int writeTimeout = unsigned(profile.advanced.writeTimeout);
        const unsigned int protocol = MYSQL_PROTOCOL_TCP;
        option(MYSQL_OPT_PROTOCOL, &protocol);
        option(MYSQL_OPT_CONNECT_TIMEOUT, &connectTimeout);
        if (readTimeout) option(MYSQL_OPT_READ_TIMEOUT, &readTimeout);
        if (writeTimeout) option(MYSQL_OPT_WRITE_TIMEOUT, &writeTimeout);
        const my_bool off = 0;
        option(MYSQL_OPT_RECONNECT, &off);
        option(MYSQL_SET_CHARSET_NAME, "utf8mb4");

        if (!profile.tls) return;
        const my_bool on = 1;
        option(MYSQL_OPT_SSL_ENFORCE, &on);
        if (profile.ssl.verification == SslVerification::Identity)
            option(MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &on);
        stringOption(MYSQL_OPT_SSL_CA, profile.ssl.caFile);
        stringOption(MYSQL_OPT_SSL_CERT, profile.ssl.certificateFile);
        stringOption(MYSQL_OPT_SSL_KEY, profile.ssl.keyFile);
        stringOption(MYSQL_OPT_SSL_CIPHER, profile.ssl.ciphers);
        stringOption(MYSQL_OPT_TLS_VERSION, profile.ssl.tlsVersions);
    }

    QueryResult readResult(QueryLimits limits, const Cancellation& cancel) {
        native::Collector collector(limits);
        std::unique_ptr<MYSQL_RES, decltype(&::mysql_free_result)>
            result(api_.mysql_use_result(connection_), api_.mysql_free_result);
        const auto finish = [&] { return std::move(collector.result); };
        if (!result) {
            if (api_.mysql_field_count(connection_) && !cancel->load()) raiseError();
            const auto affected = api_.mysql_affected_rows(connection_);
            if (affected != static_cast<my_ulonglong>(-1))
                collector.result.affectedRows = qint64(affected);
            return finish();
        }
        const auto count = api_.mysql_num_fields(result.get());
        if (count > 4096) {
            // Keep draining the protocol through mysql_free_result on unwinding.
            native::fail("结果列数超出显示上限");
        }
        const auto fields = api_.mysql_fetch_fields(result.get());
        for (unsigned int i = 0; i < count; ++i) {
            collector.result.columns << QString::fromUtf8(fields[i].name);
            collector.result.columnTypes << columnType(fields[i]);
        }
        while (!cancel->load()) {
            const auto record = api_.mysql_fetch_row(result.get());
            if (!record) break;
            const auto lengths = api_.mysql_fetch_lengths(result.get());
            QVector<QVariant> row;
            row.reserve(int(count));
            for (unsigned int i = 0; i < count; ++i) {
                if (!record[i]) { row << QVariant{}; continue; }
                const auto take = std::min(lengths[i], static_cast<unsigned long>(limits.maxCellBytes));
                collector.result.cellTruncated |= take < lengths[i];
                if (binaryField(fields[i])) row << QByteArray(record[i], int(take));
                else {
                    const auto value = QByteArray(record[i], int(take));
                    const auto text = QString::fromUtf8(value);
                    if (limits.rejectInvalidTextEncoding && take == lengths[i] && text.toUtf8() != value)
                        native::fail("OceanBase 返回了无法无损解码的文本字段");
                    row << text;
                }
            }
            if (!collector.add(std::move(row))) break;
        }
        if (!cancel->load() && api_.mysql_errno(connection_)) raiseError();
        return finish();
    }

    struct PendingLob {
        qsizetype row, column;
        enum_field_types type;
    };
    struct PreparedResult {
        QueryResult result;
        QVector<PendingLob> lobs;
    };

    PreparedResult readPreparedResult(MYSQL_STMT* statement, QueryLimits limits, const Cancellation& cancel) {
        native::Collector collector(limits);
        QVector<PendingLob> lobs;
        const auto check = [&](int status) { checkStatement(statement, status); };
        const std::unique_ptr<MYSQL_RES, decltype(&::mysql_free_result)>
            metadata(api_.mysql_stmt_result_metadata(statement), api_.mysql_free_result);
        if (!metadata) {
            if (api_.mysql_stmt_field_count(statement)) check(1);
            const auto affected = api_.mysql_stmt_affected_rows(statement);
            if (affected != static_cast<my_ulonglong>(-1))
                collector.result.affectedRows = qint64(affected);
            return {std::move(collector.result), std::move(lobs)};
        }
        const auto count = api_.mysql_num_fields(metadata.get());
        if (count > 4096) native::fail("OceanBase 结果列数超出显示上限");
        const auto* fields = api_.mysql_fetch_fields(metadata.get());
        struct Output {
            QByteArray bytes;
            unsigned long length = 0;
            my_bool isNull = 0, error = 0;
        };
        std::vector<Output> storage(count);
        std::vector<MYSQL_BIND> outputs(count);
        for (unsigned i = 0; i < count; ++i) {
            const auto& field = fields[i];
            collector.result.columns << QString::fromUtf8(field.name);
            collector.result.columnTypes << columnType(field);
            auto& saved = storage[i];
            // The LOB fetch codec requires space for a locator header.
            saved.bytes.resize(std::max(64, std::min(256, limits.maxCellBytes)));
            auto& binding = outputs[i];
            binding.buffer_type = field.type == MYSQL_TYPE_ORA_BLOB || field.type == MYSQL_TYPE_ORA_CLOB
                ? field.type : binaryField(field) ? MYSQL_TYPE_BLOB : MYSQL_TYPE_STRING;
            binding.buffer = saved.bytes.data();
            binding.buffer_length = static_cast<unsigned long>(saved.bytes.size());
            binding.length = &saved.length;
            binding.is_null = &saved.isNull;
            binding.error = &saved.error;
        }
        check(api_.mysql_stmt_bind_result(statement, outputs.data()));
        while (!cancel->load()) {
            const auto status = api_.mysql_stmt_fetch(statement);
            if (status == MYSQL_NO_DATA) break;
            if (status != MYSQL_DATA_TRUNCATED) check(status);
            QVector<QVariant> values;
            values.reserve(int(count));
            for (unsigned i = 0; i < count; ++i) {
                const auto& saved = storage[i];
                if (saved.isNull) {
                    values << QVariant{};
                    continue;
                }
                const auto& field = fields[i];
                const bool locator = field.type == MYSQL_TYPE_ORA_CLOB || field.type == MYSQL_TYPE_ORA_BLOB;
                const auto cap = static_cast<unsigned long>(limits.maxCellBytes) +
                    (locator ? MAX_OB_LOB_LOCATOR_HEADER_LENGTH : 0);
                const auto bytes = std::min(saved.length, cap);
                QByteArray value;
                if (bytes <= static_cast<unsigned long>(saved.bytes.size())) {
                    value = QByteArray(saved.bytes.constData(), int(bytes));
                } else {
                    value.resize(int(bytes));
                    auto binding = outputs[i];
                    binding.buffer = value.data();
                    binding.buffer_length = bytes;
                    check(api_.mysql_stmt_fetch_column(statement, &binding, i, 0));
                }
                collector.result.cellTruncated |= bytes < saved.length;
                if (locator) {
                    if (value.size() < MAX_OB_LOB_LOCATOR_HEADER_LENGTH)
                        native::fail("OceanBase 返回了不完整的 LOB 定位信息");
                    unsigned long offset = 0, length = 0;
                    bool inRow = false;
                    bool external = false;
                    const auto version = static_cast<unsigned char>(value.at(4));
                    if (version == 1) {
                        OB_LOB_LOCATOR header{};
                        std::memcpy(&header, value.constData(), MAX_OB_LOB_LOCATOR_HEADER_LENGTH);
                        offset = header.payload_offset_;
                        length = header.payload_size_;
                        inRow = true;
                    } else if (version == 2) {
                        OB_LOB_LOCATOR_V2 header{};
                        std::memcpy(&header, value.constData(), MAX_OB_LOB_LOCATOR_HEADER_LENGTH);
                        offset = header.extern_header.payload_offset_;
                        length = header.extern_header.payload_size_;
                        inRow = header.common.is_inrow_;
                        external = header.common.has_extern && bytes == saved.length &&
                            quint64(offset) + length <= quint64(value.size() - MAX_OB_LOB_LOCATOR_HEADER_LENGTH) &&
                            offset + quint64(length) >= sizeof(uint16_t);
                    }
                    if (!inRow && external) {
                        lobs << PendingLob{collector.result.rows.size(), qsizetype(i), field.type};
                        values << std::move(value);
                        continue;
                    }
                    const auto bodyStart = MAX_OB_LOB_LOCATOR_HEADER_LENGTH + offset;
                    if (!inRow || bodyStart > static_cast<unsigned long>(value.size())) {
                        collector.result.cellTruncated = true;
                        values << QString("[OceanBase LOB 需通过原生 SQL 分段读取]");
                        continue;
                    }
                    const auto take = std::min(length, static_cast<unsigned long>(value.size()) - bodyStart);
                    collector.result.cellTruncated |= take < length;
                    value = value.mid(int(bodyStart), int(take));
                }
                if (binaryField(field)) values << value;
                else {
                    const auto text = QString::fromUtf8(value);
                    if (limits.rejectInvalidTextEncoding && !collector.result.cellTruncated && text.toUtf8() != value)
                        native::fail("OceanBase 返回了无法无损解码的文本字段");
                    values << text;
                }
            }
            if (!collector.add(std::move(values))) break;
        }
        if (!cancel->load()) check(api_.mysql_stmt_free_result(statement));
        return {std::move(collector.result), std::move(lobs)};
    }

    void resolveLobs(PreparedResult& prepared, QueryLimits limits, qint64& remaining,
                     const Cancellation& cancel) {
        auto& result = prepared.result;
        for (const auto& lob : prepared.lobs) {
            if (cancel->load()) return;
            if (lob.row >= result.rows.size()) break;
            auto& cell = result.rows[lob.row][lob.column];
            auto locator = cell.toByteArray();
            result.cachedBytes -= locator.size();
            remaining += locator.size();
            const bool binary = lob.type == MYSQL_TYPE_ORA_BLOB;
            const auto expected = api_.get_ob_lob_payload_data_len(locator.data());
            const int capacity = int(std::max<qint64>(0, std::min<qint64>(
                limits.maxCellBytes, remaining / (binary ? 1 : 2))));
            if (expected < 0 || (expected > 0 && !capacity)) {
                result.cellTruncated = true;
                cell = binary ? QVariant(QByteArray("")) : QVariant(QStringLiteral(""));
                continue;
            }
            if (expected == 0) {
                cell = binary ? QVariant(QByteArray("")) : QVariant(QStringLiteral(""));
                continue;
            }
            const auto bytes = std::min<int64_t>(expected, capacity);
            QByteArray value(int(bytes), Qt::Uninitialized);
            int64_t fetched = 0, actual = 0;
            const auto status = api_.stmt_get_data_from_lobv2(connection_, locator.data(), lob.type,
                1, 1, bytes, bytes, value.data(), bytes, &fetched, &actual);
            if (cancel->load()) return;
            if (status && api_.mysql_errno(connection_)) raiseError();
            if (status || fetched < 0 || fetched > bytes || actual != expected)
                native::fail("OceanBase 未能完整读取 LOB 定位值");
            value.resize(int(fetched));
            result.cellTruncated |= fetched < expected;
            const auto cost = binary ? qint64(value.size()) : 2LL * QString::fromUtf8(value).size();
            if (!binary && limits.rejectInvalidTextEncoding && fetched == expected &&
                QString::fromUtf8(value).toUtf8() != value)
                native::fail("OceanBase 返回了无法无损解码的 LOB 文本");
            cell = binary ? QVariant(value) : QVariant(QString::fromUtf8(value));
            remaining -= cost;
            result.cachedBytes += cost;
        }
    }

public:
    explicit OceanBaseOracleDatabase(const ConnectionProfile& profile)
        : api_([]() -> Client& { static Client client; return client; }()) {
        connection_ = api_.mysql_init(nullptr);
        if (!connection_) native::fail("无法初始化 OceanBase Connector/C 会话");
        try {
            configure(profile);
            const auto host = (profile.transportHost.isEmpty() ? profile.host : profile.transportHost).toUtf8();
            const auto user = profile.user.toUtf8();
            const auto password = profile.password.toUtf8();
            const auto port = profile.transportPort ? profile.transportPort : profile.port;
            if (!api_.mysql_real_connect(connection_, host.constData(), user.constData(),
                                         password.constData(), nullptr, unsigned(port), nullptr,
                                         CLIENT_MULTI_RESULTS | CLIENT_PS_MULTI_RESULTS))
                raiseError();
            if (profile.tls && !api_.mysql_get_ssl_cipher(connection_))
                native::fail("服务端未建立此连接要求的 TLS 会话");
            if (!connection_->oracle_mode)
                native::fail("服务端租户不是 Oracle 模式，请核对用户名中的租户，或在连接设置选择 MySQL 模式。");
        } catch (...) {
            api_.mysql_close(connection_);
            throw;
        }
    }
    ~OceanBaseOracleDatabase() override { api_.mysql_close(connection_); }
    bool healthy() const override { return !broken_; }
    TransactionState transactionState() const override {
        if (broken_) return TransactionState::Unknown;
        return connection_->server_status & SERVER_STATUS_IN_TRANS ? TransactionState::Active : TransactionState::Idle;
    }
    void setAutoCommit(bool value) override {
        if (value == bool(connection_->server_status & SERVER_STATUS_AUTOCOMMIT)) return;
        if (api_.mysql_autocommit(connection_, value ? 1 : 0)) raiseError();
    }
    void setQuerySchema(const QString& schema, const Cancellation& cancel) override {
        if (schema.isEmpty() || schema.contains(QChar(0))) native::fail("请选择有效的 Schema");
        auto identifier = schema;
        identifier.replace("\"", "\"\"");
        execute("ALTER SESSION SET CURRENT_SCHEMA = \"" + identifier + '"', {}, cancel);
    }
    QueryResult transaction(TransactionAction action, const Cancellation& cancel) override {
        if (cancel->load()) { QueryResult result; result.cancelled = true; return result; }
        if (action == TransactionAction::Begin) setAutoCommit(false);
        else if (action == TransactionAction::Commit) return execute("COMMIT", {}, cancel);
        else if (action == TransactionAction::Rollback) return execute("ROLLBACK", {}, cancel);
        return {};
    }
    QString serverVersion() override {
        if (version_.isEmpty()) {
            const auto response = execute("SELECT OB_VERSION() FROM DUAL", {}, cancellation());
            if (response.rows.isEmpty() || response.rows.first().isEmpty())
                native::fail("无法读取 OceanBase 服务端版本");
            version_ = response.rows.first().first().toString();
        }
        return version_;
    }

    QueryResult execute(const QString& statement, QueryLimits limits, const Cancellation& cancel) override {
        const auto sql = preparedSql(statement, definitionMode_);
        native::Collector validateLimits(limits);
        const auto cancelled = [] { QueryResult result; result.cancelled = true; return result; };
        if (cancel->load()) return cancelled();
        const auto socket = api_.mysql_get_socket(connection_);
        native::CancelWatch watch(cancel, [socket] {
#ifdef _WIN32
            ::shutdown(SOCKET(socket), SD_BOTH);
#else
            ::shutdown(socket, SHUT_RDWR);
#endif
        });
        const auto abort = [&] { broken_ = true; return cancelled(); };
        if (api_.mysql_real_query(connection_, sql.constData(), static_cast<unsigned long>(sql.size()))) {
            if (cancel->load()) return abort();
            raiseError();
        }
        auto first = readResult(limits, cancel);
        qint64 remaining = limits.maxBytes - first.cachedBytes;
        while (!cancel->load()) {
            const auto next = api_.mysql_next_result(connection_);
            if (next < 0) break;
            if (next > 0) {
                if (cancel->load()) return abort();
                raiseError();
            }
            if (remaining < 128 || first.moreResults.size() >= 31) {
                const auto discarded = api_.mysql_use_result(connection_);
                if (discarded) api_.mysql_free_result(discarded);
                else if (api_.mysql_field_count(connection_) && !cancel->load()) raiseError();
                first.truncated = true;
                continue;
            }
            auto current = limits;
            current.maxBytes = remaining;
            auto result = readResult(current, cancel);
            remaining -= result.cachedBytes;
            first.moreResults << std::move(result);
        }
        return cancel->load() ? abort() : std::move(first);
    }

    QueryResult executeBound(const QString& query, const QVector<QVariant>& values, QueryLimits limits,
                             const Cancellation& cancel) override {
        if (values.isEmpty()) return execute(query, limits, cancel);
        const auto sql = preparedSql(query, definitionMode_);
        native::Collector validated(limits);
        const auto cancelled = [] { QueryResult result; result.cancelled = true; return result; };
        if (cancel->load()) return cancelled();
        const auto socket = api_.mysql_get_socket(connection_);
        native::CancelWatch watch(cancel, [socket] {
#ifdef _WIN32
            ::shutdown(SOCKET(socket), SD_BOTH);
#else
            ::shutdown(socket, SHUT_RDWR);
#endif
        });
        try {
            const std::unique_ptr<MYSQL_STMT, decltype(&::mysql_stmt_close)>
                statement(api_.mysql_stmt_init(connection_), api_.mysql_stmt_close);
            if (!statement) raiseError();
            const auto check = [&](int status) { checkStatement(statement.get(), status); };
            check(api_.mysql_stmt_prepare(statement.get(), sql.constData(), static_cast<unsigned long>(sql.size())));
            if (api_.mysql_stmt_param_count(statement.get()) != static_cast<unsigned long>(values.size()))
                native::fail("OceanBase 预编译语句的参数数目与传入值不一致");
            struct Input {
                QByteArray bytes;
                unsigned long length = 0;
            };
            std::vector<Input> storage(values.size());
            std::vector<MYSQL_BIND> bindings(values.size());
            for (int i = 0; i < values.size(); ++i) {
                auto& binding = bindings[i];
                const auto& value = values[i];
                if (!value.isValid() || value.isNull()) {
                    binding.buffer_type = MYSQL_TYPE_NULL;
                    continue;
                }
                auto& saved = storage[i];
                binding.buffer_type = MYSQL_TYPE_STRING;
                if (value.userType() == qMetaTypeId<OracleInput>()) {
                    const auto input = value.value<OracleInput>();
                    saved.bytes = input.bytes;
                    if (input.kind == OracleInputKind::Number) binding.buffer_type = MYSQL_TYPE_NEWDECIMAL;
                    if (input.kind == OracleInputKind::Blob) binding.buffer_type = MYSQL_TYPE_BLOB;
                    if (input.kind == OracleInputKind::NationalClob) binding.buffer_type = MYSQL_TYPE_OB_NVARCHAR2;
                } else if (value.userType() == QMetaType::QByteArray) {
                    saved.bytes = value.toByteArray();
                    binding.buffer_type = MYSQL_TYPE_OB_RAW;
                } else {
                    saved.bytes = value.toString().toUtf8();
                    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::UInt ||
                        value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong)
                        binding.buffer_type = MYSQL_TYPE_NEWDECIMAL;
                }
                saved.length = static_cast<unsigned long>(saved.bytes.size());
                binding.buffer = saved.bytes.data();
                binding.buffer_length = saved.length;
                binding.length = &saved.length;
            }
            check(api_.mysql_stmt_bind_param(statement.get(), bindings.data()));
            check(api_.mysql_stmt_execute(statement.get()));
            auto first = readPreparedResult(statement.get(), limits, cancel);
            auto remaining = limits.maxBytes - first.result.cachedBytes;
            QVector<PreparedResult> extraResults;
            while (!cancel->load()) {
                const auto next = api_.mysql_stmt_next_result(statement.get());
                if (next < 0) break;
                check(next);
                if (extraResults.size() >= 31 || remaining < 128) {
                    check(api_.mysql_stmt_free_result(statement.get()));
                    first.result.truncated = true;
                    continue;
                }
                auto current = limits;
                current.maxBytes = remaining;
                auto extra = readPreparedResult(statement.get(), current, cancel);
                remaining -= extra.result.cachedBytes;
                extraResults << std::move(extra);
            }
            // Locator reads use the same connection, after every result set is drained.
            resolveLobs(first, limits, remaining, cancel);
            for (auto& extra : extraResults) {
                resolveLobs(extra, limits, remaining, cancel);
                first.result.moreResults << std::move(extra.result);
            }
            if (!cancel->load()) return std::move(first.result);
        } catch (const std::exception&) {
            if (!cancel->load()) throw;
        }
        broken_ = true;
        return cancelled();
    }
    QStringList tables() override {
        const auto result = execute("SELECT TABLE_NAME FROM USER_TABLES ORDER BY TABLE_NAME",
                                    {}, cancellation());
        QStringList names;
        for (const auto& row : result.rows) if (!row.isEmpty()) names << row.front().toString();
        return names;
    }
};
} // namespace

bool oceanBaseOracleClientAvailable() {
    return QFileInfo(libraryPath()).isFile();
}

std::unique_ptr<Database> connectOceanBaseOracle(const ConnectionProfile& profile) {
    if (!oceanBaseOracleClientAvailable())
        native::fail("找不到 OceanBase Connector/C，请使用包含 Oracle 租户驱动的 Quesail 构建。");
    return std::make_unique<OceanBaseOracleDatabase>(profile);
}
} // namespace quesail
