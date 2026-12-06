#include "navidog/database.hpp"
#include "navidog/namespace_design.hpp"
#include "navidog/ssh_tunnel.hpp"
#include "collector.hpp"
#include "cancel_watch.hpp"
#include <ibase.h>
#include <QScopeGuard>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <vector>

namespace navidog {
namespace {
QString firebirdError(const ISC_STATUS *status) {
    QStringList lines;
    char text[512];
    while (lines.size() < 8 && fb_interpret(text, sizeof(text), &status))
        lines << QString::fromUtf8(text);
    return lines.isEmpty() ? QString("Firebird 请求失败") : lines.join('\n');
}
void check(ISC_STATUS code, const ISC_STATUS *status) {
    if (code != 0) native::fail(firebirdError(status));
}
void dpbString(QByteArray &dpb, char tag, const QByteArray &bytes) {
    if (bytes.size() > 255 || bytes.contains('\0')) native::fail("Firebird 连接选项无效或过长");
    dpb.append(tag);
    dpb.append(char(bytes.size()));
    dpb.append(bytes);
}
void dpbByte(QByteArray& dpb, char tag, unsigned char value) {
    dpb.append(tag);
    dpb.append(char(1));
    dpb.append(char(value));
}
QByteArray firebirdAddress(const ConnectionProfile& profile) {
    auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
    if (host.contains(':') && !host.startsWith('[')) host = '[' + host + ']';
    const auto address = ("inet://" + host + ':' + QString::number(profile.transportPort ? profile.transportPort : profile.port) +
                          '/' + profile.database).toUtf8();
    if (address.size() > 4096) native::fail("Firebird 连接地址过长");
    return address;
}

QByteArray firebirdDpb(const ConnectionProfile& profile) {
    QByteArray dpb(1, char(isc_dpb_version1));
    dpbString(dpb, isc_dpb_user_name, profile.user.toUtf8());
    dpbString(dpb, isc_dpb_password, profile.password.toUtf8());
    dpbString(dpb, isc_dpb_lc_ctype, "UTF8");
    dpbString(dpb, isc_dpb_config,
              "Providers = Remote\nWireCrypt = Required\nConnectionTimeout = " + QByteArray::number(profile.advanced.connectTimeout));
    return dpb;
}

qint64 affectedRows(isc_stmt_handle &statement) {
    ISC_STATUS_ARRAY status{};
    const char item = isc_info_sql_records;
    ISC_UCHAR reply[64]{};
    if (isc_dsql_sql_info(status, &statement, 1, &item, sizeof(reply), reinterpret_cast<char *>(reply)) != 0 ||
        reply[0] != isc_info_sql_records)
        return 0;
    const auto end = 3 + isc_portable_integer(reply + 1, 2);
    if (end > int(sizeof(reply))) return 0;
    qint64 rows = 0;
    for (ISC_INT64 offset = 3; offset + 3 <= end && reply[offset] != isc_info_end;) {
        const auto code = reply[offset];
        const auto size = isc_portable_integer(reply + offset + 1, 2);
        offset += 3;
        if (size < 1 || size > 8 || offset + size > end) return 0;
        if (code == isc_info_req_insert_count || code == isc_info_req_update_count || code == isc_info_req_delete_count)
            rows += isc_portable_integer(reply + offset, short(size));
        offset += size;
    }
    return rows;
}

bool executesProcedure(const QByteArray &text) {
    constexpr std::string_view execute = "EXECUTE";
    constexpr std::string_view procedure = "PROCEDURE";
    const auto equalWord = [](std::string_view text, std::string_view uppercase) {
        return text.size() == uppercase.size() &&
            std::equal(text.begin(), text.end(), uppercase.begin(), [](char ch, char keyword) {
                return (ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch) == keyword;
            });
    };
    auto view = std::string_view(text.constData(), std::size_t(text.size()));
    if (view.substr(0, 3) == "\xef\xbb\xbf") view.remove_prefix(3);
    view.remove_prefix(std::min(view.find_first_not_of(" \t\n\r\f\v"), view.size()));
    if (view.substr(0, 2) != "/*" && view.substr(0, 2) != "--" &&
        !equalWord(view.substr(0, execute.size()), execute)) return false;
    const auto tokens = sql::lex(view, sql::Dialect::Firebird).tokens;
    bool first = true;
    for (const auto &token : tokens) {
        if (token.kind == sql::TokenKind::Comment) continue;
        if (token.kind != sql::TokenKind::Word) return false;
        const auto spelling = view.substr(token.begin, token.end - token.begin);
        if (!first) return equalWord(spelling, procedure);
        if (!equalWord(spelling, execute)) return false;
        first = false;
    }
    return false;
}

struct SqlDescriptor {
    std::vector<char> storage;
    XSQLDA *resize(int count) {
        if (count < 0 || count > 4096) native::fail("Firebird 列数或参数数量超过 4096");
        storage.assign(XSQLDA_LENGTH(qMax(1, count)), 0);
        auto *descriptor = reinterpret_cast<XSQLDA *>(storage.data());
        descriptor->version = SQLDA_VERSION1;
        descriptor->sqln = short(qMax(1, count));
        return descriptor;
    }
};
struct Field {
    QByteArray bytes;
    short indicator = 0;
};

struct ArrayPreview {
    ISC_ARRAY_DESC slice{};
    int elements = 0;
    bool partial = false;
};

int arrayElementWidth(unsigned char type) {
    switch (type) {
    case blr_short: return sizeof(ISC_SHORT);
    case blr_long: return sizeof(ISC_LONG);
    case blr_int64: return sizeof(ISC_INT64);
    case blr_float: return sizeof(float);
    case blr_double: return sizeof(double);
    case blr_bool: return 1;
    default: return 0;
    }
}

template<class T>
T readArrayElement(const char *position) {
    T value{};
    std::memcpy(&value, position, sizeof(value));
    return value;
}

QByteArray arrayDecimal(ISC_INT64 value, int scale) {
    auto digits = QByteArray::number(qlonglong(value));
    const int sign = value < 0 ? 1 : 0;
    if (scale < 0) {
        const auto places = -scale;
        const auto zeros = std::max(0, places + 1 - (int(digits.size()) - sign));
        digits.insert(sign, QByteArray(zeros, '0'));
        digits.insert(int(digits.size()) - places, '.');
    } else if (scale > 0 && value) {
        digits.append(QByteArray(scale, '0'));
    }
    return digits;
}

template<class T>
QByteArray arrayFloating(const char *position) {
    const auto value = readArrayElement<T>(position);
    if (std::isfinite(value))
        return QByteArray::number(double(value), 'g', std::numeric_limits<T>::max_digits10);
    if (std::isnan(value)) return R"("NaN")";
    return value < 0 ? R"("-Infinity")" : R"("Infinity")";
}

QByteArray formatArrayElement(const ISC_ARRAY_DESC &type, const char *position) {
    switch (type.array_desc_dtype) {
    case blr_short: return arrayDecimal(readArrayElement<ISC_SHORT>(position), type.array_desc_scale);
    case blr_long: return arrayDecimal(readArrayElement<ISC_LONG>(position), type.array_desc_scale);
    case blr_int64: return arrayDecimal(readArrayElement<ISC_INT64>(position), type.array_desc_scale);
    case blr_float: return arrayFloating<float>(position);
    case blr_double: return arrayFloating<double>(position);
    case blr_bool: return *position ? "true" : "false";
    default: return {};
    }
}

void appendArrayDimension(QByteArray &text, const ISC_ARRAY_DESC &slice,
                          int dimension, const char *&position) {
    const auto &bounds = slice.array_desc_bounds[dimension];
    text += '[';
    const auto count = int(bounds.array_bound_upper) - bounds.array_bound_lower + 1;
    for (int index = 0; index < count; ++index) {
        if (index) text += ',';
        if (dimension + 1 < slice.array_desc_dimensions) {
            appendArrayDimension(text, slice, dimension + 1, position);
        } else {
            text += formatArrayElement(slice, position);
            position += slice.array_desc_length;
        }
    }
    text += ']';
}

class FirebirdDatabase final : public Database {
    isc_db_handle database_ = 0;
    isc_tr_handle transaction_ = 0;
    bool readOnly_, snapshotReads_, autoCommit_ = true, usable_ = true;
    QString version_;

    void begin() {
        const char readCommitted[]{isc_tpb_version3, isc_tpb_read_committed, isc_tpb_rec_version,
                                   isc_tpb_nowait, char(readOnly_ ? isc_tpb_read : isc_tpb_write)};
        const char readSnapshot[]{isc_tpb_version3, isc_tpb_concurrency, isc_tpb_nowait, isc_tpb_read};
        const auto* tpb=snapshotReads_ ? readSnapshot : readCommitted;
        const auto size=snapshotReads_ ? sizeof(readSnapshot) : sizeof(readCommitted);
        ISC_STATUS_ARRAY status{};
        check(isc_start_transaction(status, &transaction_, 1, &database_, short(size), tpb), status);
    }
    void finish(bool commit) {
        ISC_STATUS_ARRAY status{};
        if (commit) check(isc_commit_transaction(status, &transaction_), status);
        else check(isc_rollback_transaction(status, &transaction_), status);
    }
    bool arrayBoundsFitDescriptor(const QByteArray &relation, const QByteArray &field) {
        // Firebird stores 32-bit bounds in the catalog but the legacy client
        // descriptor presents signed 16-bit bounds. Detect lossy descriptors.
        const auto literal = [](QByteArray value) {
            return "'" + value.replace("'", "''") + "'";
        };
        const auto sql = "SELECT MIN(d.RDB$LOWER_BOUND), MAX(d.RDB$UPPER_BOUND) "
            "FROM RDB$FIELD_DIMENSIONS d JOIN RDB$RELATION_FIELDS f ON f.RDB$FIELD_SOURCE=d.RDB$FIELD_NAME "
            "WHERE f.RDB$RELATION_NAME=" + literal(relation) + " AND f.RDB$FIELD_NAME=" + literal(field);
        SqlDescriptor descriptor;
        auto *output = descriptor.resize(2);
        output->sqld = 2;
        std::array<ISC_LONG, 2> bounds{};
        std::array<short, 2> nulls{};
        for (std::size_t index = 0; index < bounds.size(); ++index) {
            auto &column = output->sqlvar[index];
            column.sqltype = SQL_LONG | 1;
            column.sqllen = sizeof(bounds[index]);
            column.sqldata = reinterpret_cast<char *>(&bounds[index]);
            column.sqlind = &nulls[index];
        }
        ISC_STATUS_ARRAY status{};
        return isc_dsql_exec_immed2(status, &database_, &transaction_, 0, sql.constData(),
                                   SQL_DIALECT_V6, nullptr, output) == 0 &&
            nulls.front() == 0 && nulls.back() == 0 &&
            bounds.front() >= std::numeric_limits<ISC_SHORT>::min() &&
            bounds.back() <= std::numeric_limits<ISC_SHORT>::max();
    }
    ArrayPreview describeArray(const XSQLVAR &column, int limit) {
        ArrayPreview preview;
        if (column.relname_length < 1 || column.relname_length > int(sizeof(column.relname)) ||
            column.sqlname_length < 1 || column.sqlname_length > int(sizeof(column.sqlname)))
            return preview;
        const QByteArray relation(column.relname, column.relname_length);
        const QByteArray name(column.sqlname, column.sqlname_length);
        ISC_STATUS_ARRAY status{};
        auto &slice = preview.slice;
        if (isc_array_lookup_bounds(status, &database_, &transaction_, relation.constData(),
                                    name.constData(), &slice) != 0)
            return preview;
        const auto width = arrayElementWidth(slice.array_desc_dtype);
        const auto dimensions = slice.array_desc_dimensions;
        if (!width || width != slice.array_desc_length || dimensions < 1 ||
            dimensions > int(sizeof(slice.array_desc_bounds) / sizeof(slice.array_desc_bounds[0])) ||
            slice.array_desc_scale < -38 || slice.array_desc_scale > 38 ||
            !arrayBoundsFitDescriptor(relation, name))
            return preview;
        // Restrict the wire request before allocating any result storage. Keep
        // the contiguous leading rectangle, reducing outer axes after inner ones.
        auto budget = qBound(1, limit / qMax(width, 2), 4096);
        auto elements = 1;
        for (int dimension = dimensions - 1; dimension >= 0; --dimension) {
            auto &bounds = slice.array_desc_bounds[dimension];
            const auto length = int(bounds.array_bound_upper) - bounds.array_bound_lower + 1;
            if (length < 1) return {};
            const auto take = qMin(length, budget);
            preview.partial |= take != length;
            bounds.array_bound_upper = ISC_SHORT(bounds.array_bound_lower + take - 1);
            elements *= take;
            budget /= take;
        }
        preview.elements = elements;
        return preview;
    }
    QVariant array(const ISC_QUAD &id, const ArrayPreview &preview, int limit,
                   QueryResult &out, const Cancellation &cancel) {
        const auto omitted = [&] {
            out.cellTruncated = true;
            const auto message = QStringLiteral("ARRAY（预览不可用）");
            return QVariant(message.toUtf8().size() <= limit ? message : QStringLiteral("ARRAY").left(limit));
        };
        if (!preview.elements || cancel->load()) return omitted();
        const auto &slice = preview.slice;
        const auto size = preview.elements * slice.array_desc_length;
        QByteArray bytes(size, '\0');
        ISC_STATUS_ARRAY status{};
        auto key = id;
        ISC_LONG fetched = size;
        if (isc_array_get_slice(status, &database_, &transaction_, &key, &slice, bytes.data(), &fetched) != 0 ||
            fetched != size || cancel->load())
            return omitted();
        const char *position = bytes.constData();
        QByteArray text;
        text.reserve(qMin(limit, 4 * preview.elements));
        appendArrayDimension(text, slice, 0, position);
        out.cellTruncated |= preview.partial || text.size() > limit;
        if (text.size() > limit) return omitted();
        return QString::fromUtf8(text);
    }
    ISC_QUAD binaryParameter(const QByteArray& bytes, const Cancellation& cancel) {
        constexpr qsizetype segmentSize = 16384;
        constexpr qsizetype maxBytes = 1024 * 1024;
        if (bytes.size() > maxBytes)
            native::fail("Firebird 二进制参数超过 1 MiB");
        ISC_STATUS_ARRAY status{};
        isc_blob_handle handle = 0;
        ISC_QUAD id{};
        check(isc_create_blob2(status, &database_, &transaction_, &handle, &id, 0, nullptr), status);
        const auto abort = qScopeGuard([&] {
            if (handle) {
                ISC_STATUS_ARRAY ignored{};
                isc_cancel_blob(ignored, &handle);
            }
        });
        for (qsizetype offset = 0; offset < bytes.size(); offset += segmentSize) {
            if (cancel->load())
                native::fail("操作已停止");
            const auto length = static_cast<unsigned short>(qMin(segmentSize, bytes.size() - offset));
            check(isc_put_segment(status, &handle, length, bytes.constData() + offset), status);
        }
        check(isc_close_blob(status, &handle), status);
        return id;
    }

    QVariant blob(const ISC_QUAD &id, bool text, int limit, QueryResult &out, const Cancellation &cancel) {
        ISC_STATUS_ARRAY status{};
        isc_blob_handle handle = 0;
        auto key = id;
        check(isc_open_blob2(status, &database_, &transaction_, &handle, &key, 0, nullptr), status);
        const auto close = qScopeGuard([&] { ISC_STATUS_ARRAY ignored{}; isc_close_blob(ignored, &handle); });
        QByteArray bytes;
        char buffer[8192];
        while (!cancel->load() && bytes.size() <= limit) {
            unsigned short size = 0;
            const auto code = isc_get_segment(status, &handle, &size,
                static_cast<unsigned short>(qMin<int>(sizeof(buffer), limit + 1 - bytes.size())), buffer);
            if (code == isc_segstr_eof) break;
            if (code != 0 && code != isc_segment) check(code, status);
            bytes.append(buffer, size);
        }
        if (bytes.size() > limit) { bytes.truncate(limit); out.cellTruncated = true; }
        return text ? QVariant(QString::fromUtf8(bytes)) : QVariant(bytes);
    }

public:
    explicit FirebirdDatabase(const ConnectionProfile &profile)
        : readOnly_(profile.readOnly), snapshotReads_(profile.readOnly && profile.firebirdSnapshotReads) {
        const auto address = firebirdAddress(profile);
        auto dpb = firebirdDpb(profile);
        ISC_STATUS_ARRAY status{};
        const auto attached = isc_attach_database(status, short(address.size()), address.constData(), &database_, short(dpb.size()), dpb.constData());
        dpb.fill('\0');
        check(attached, status);
        try {
            auto result = execute("SELECT RDB$GET_CONTEXT('SYSTEM', 'ENGINE_VERSION') FROM RDB$DATABASE", {}, cancellation());
            if (!result.error.isEmpty()) native::fail(result.error);
            version_ = result.rows.value(0).value(0).toString();
        } catch (...) {
            isc_detach_database(status, &database_);
            throw;
        }
    }
    ~FirebirdDatabase() override {
        ISC_STATUS_ARRAY status{};
        if (transaction_) isc_rollback_transaction(status, &transaction_);
        if (database_) isc_detach_database(status, &database_);
    }
    QString serverVersion() override { return version_; }
    bool healthy() const override { return usable_; }
    TransactionState transactionState() const override { return transaction_ ? TransactionState::Active : TransactionState::Idle; }
    void setAutoCommit(bool enabled) override { autoCommit_ = enabled; }
    QStringList tables() override { return {}; }
    QueryResult transaction(TransactionAction action, const Cancellation &cancel) override {
        QueryResult out;
        if (cancel->load()) { out.cancelled = true; return out; }
        if (action == TransactionAction::Begin) {
            if (transaction_) out.error = "Firebird 事务已开启";
            else begin();
        } else if (transaction_) finish(action == TransactionAction::Commit);
        return out;
    }
    QueryResult readPreparedPlan(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        native::validate(sql, sql::Dialect::Firebird);
        native::Collector collector(limits);
        auto &result = collector.result;
        if (cancel->load()) { result.cancelled = true; return result; }
        const bool isolatedTransaction = !transaction_;
        try {
            if (isolatedTransaction) begin();
            {
                auto attachment = database_;
                native::CancelWatch watch(cancel, [attachment]() mutable {
                    ISC_STATUS_ARRAY status{};
                    fb_cancel_operation(status, &attachment, fb_cancel_raise);
                });
                ISC_STATUS_ARRAY status{};
                isc_stmt_handle statement = 0;
                check(isc_dsql_allocate_statement(status, &database_, &statement), status);
                const auto drop = qScopeGuard([&] {
                    ISC_STATUS_ARRAY ignored{};
                    isc_dsql_free_statement(ignored, &statement, DSQL_drop);
                });
                const auto text = sql.toUtf8();
                if (text.size() > 65535) native::fail("Firebird 单条 SQL 超过 64 KiB");
                check(isc_dsql_prepare(status, &transaction_, &statement, static_cast<unsigned short>(text.size()),
                                       text.constData(), SQL_DIALECT_V6, nullptr), status);
                if (!cancel->load()) {
                    const char items[]{isc_info_sql_explain_plan, isc_info_end};
                    const auto capacity = qBound(8, limits.maxCellBytes + 4, 32767);
                    QByteArray buffer(capacity, '\0');
                    check(isc_dsql_sql_info(status, &statement, short(sizeof(items)), items,
                                           short(buffer.size()), buffer.data()), status);
                    if (buffer[0] == isc_info_sql_explain_plan) {
                        const auto size = isc_vax_integer(buffer.constData() + 1, 2);
                        if (size < 1 || size > buffer.size() - 4) native::fail("Firebird 执行计划返回长度无效");
                        result.cellTruncated = buffer[3 + size] == isc_info_truncated;
                        result.columns << "PLAN";
                        collector.add({QString::fromUtf8(buffer.constData() + 3, size)});
                    } else if (buffer[0] == isc_info_truncated) {
                        result.cellTruncated = true;
                    } else {
                        native::fail("Firebird 未返回详细执行计划");
                    }
                }
            }
            result.cancelled = cancel->load();
            if (isolatedTransaction) finish(false);
        } catch (const std::exception &error) {
            result.cancelled = cancel->load();
            if (!result.cancelled) result.error = QString::fromUtf8(error.what());
            if (isolatedTransaction && transaction_) {
                try { finish(false); } catch (...) { usable_ = false; }
            }
        }
        return result;
    }
    QueryResult execute(const QString &sql, QueryLimits limits, const Cancellation &cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }
    QueryResult executeBound(const QString &sql, const QVector<QVariant> &parameters,
                             QueryLimits limits, const Cancellation &cancel) override {
        native::validate(sql, sql::Dialect::Firebird, definitionMode_);
        native::Collector collector(limits);
        auto &out = collector.result;
        if (cancel->load()) { out.cancelled = true; return out; }
        const bool implicit = !transaction_ && autoCommit_;
        try {
            if (!transaction_) begin();
            {
                auto attachment = database_;
                native::CancelWatch watch(cancel, [attachment]() mutable {
                    ISC_STATUS_ARRAY status{};
                    fb_cancel_operation(status, &attachment, fb_cancel_raise);
                });
                ISC_STATUS_ARRAY status{};
                isc_stmt_handle statement = 0;
                check(isc_dsql_allocate_statement(status, &database_, &statement), status);
                const auto drop = qScopeGuard([&] { ISC_STATUS_ARRAY ignored{}; isc_dsql_free_statement(ignored, &statement, DSQL_drop); });
                const auto text = sql.toUtf8();
                if (text.size() > 65535) native::fail("Firebird 单条 SQL 超过 64 KiB");
                SqlDescriptor outputBuffer, inputBuffer;
                auto *output = outputBuffer.resize(1);
                check(isc_dsql_prepare(status, &transaction_, &statement, static_cast<unsigned short>(text.size()), text.constData(), SQL_DIALECT_V6, output), status);
                if (output->sqld > output->sqln) {
                    output = outputBuffer.resize(output->sqld);
                    check(isc_dsql_describe(status, &statement, SQL_DIALECT_V6, output), status);
                }
                auto *input = inputBuffer.resize(int(parameters.size()));
                check(isc_dsql_describe_bind(status, &statement, SQL_DIALECT_V6, input), status);
                if (input->sqld != parameters.size()) native::fail("Firebird 参数数量不匹配");
                std::vector<Field> bound(parameters.size()), fields(output->sqld);
                for (int i = 0; i < input->sqld; ++i) {
                    const auto &value = parameters[i];
                    auto &field = bound[i];
                    auto &v = input->sqlvar[i];
                    field.indicator = !value.isValid() || value.isNull() ? -1 : 0;
                    if (value.userType() == QMetaType::QByteArray) {
                        if ((v.sqltype & ~1) != SQL_BLOB || v.sqlsubtype != 0)
                            native::fail("Firebird 二进制参数需要 BLOB SUB_TYPE 0 字段");
                        const auto id = field.indicator == -1 ? ISC_QUAD{} : binaryParameter(value.toByteArray(), cancel);
                        field.bytes = QByteArray(reinterpret_cast<const char*>(&id), sizeof(id));
                        v.sqltype = SQL_BLOB | 1;
                        v.sqllen = sizeof(id);
                        v.sqldata = field.bytes.data();
                        v.sqlind = &field.indicator;
                        continue;
                    }
                    const auto bytes = value.toString().toUtf8();
                    if (bytes.size() > 32765) native::fail("Firebird 文本参数超过 32765 字节");
                    const auto length = short(bytes.size());
                    field.bytes.resize(sizeof(length));
                    std::memcpy(field.bytes.data(), &length, sizeof(length));
                    field.bytes.append(bytes);
                    v.sqltype = SQL_VARYING | 1;
                    v.sqllen = length;
                    v.sqldata = field.bytes.data();
                    v.sqlind = &field.indicator;
                }
                std::map<int, ArrayPreview> arrays;
                for (int i = 0; i < output->sqld; ++i) {
                    auto &v = output->sqlvar[i];
                    auto &field = fields[i];
                    out.columns << QString::fromUtf8(v.aliasname, v.aliasname_length);
                    const auto type = v.sqltype & ~1;
                    out.columnTypes << (type == SQL_ARRAY ? QStringLiteral("ARRAY") : QString{});
                    if (type == SQL_BLOB || type == SQL_ARRAY) field.bytes.resize(sizeof(ISC_QUAD));
                    else if (type == SQL_NULL) field.bytes.resize(1);
                    else {
                        const auto capacity = type == SQL_TEXT || type == SQL_VARYING ? qMax<short>(1, v.sqllen) : 256;
                        v.sqltype = SQL_VARYING | 1;
                        v.sqllen = short(capacity);
                        field.bytes.resize(capacity + int(sizeof(short)));
                    }
                    v.sqldata = field.bytes.data();
                    v.sqlind = &field.indicator;
                }
                const bool procedureRow = output->sqld && executesProcedure(text);
                const auto executeInput = input->sqld ? input : nullptr;
                if (procedureRow)
                    check(isc_dsql_execute2(status, &transaction_, &statement, SQL_DIALECT_V6, executeInput, output), status);
                else
                    check(isc_dsql_execute(status, &transaction_, &statement, SQL_DIALECT_V6, executeInput), status);
                while (output->sqld && !cancel->load()) {
                    if (!procedureRow) {
                        const auto state = isc_dsql_fetch(status, &statement, SQL_DIALECT_V6, output);
                        if (state == 100) break;
                        check(state, status);
                    }
                    if (out.rows.size() >= limits.maxRows) { out.truncated = true; break; }
                    QVector<QVariant> row;
                    row.reserve(output->sqld);
                    for (int i = 0; i < output->sqld; ++i) {
                        const auto &field = fields[i];
                        const auto &metadata = output->sqlvar[i];
                        if (field.indicator < 0 || (metadata.sqltype & ~1) == SQL_NULL) { row << QVariant{}; continue; }
                        const auto type = metadata.sqltype & ~1;
                        if (type == SQL_ARRAY || type == SQL_BLOB) {
                            ISC_QUAD id;
                            std::memcpy(&id, field.bytes.constData(), sizeof(id));
                            if (type == SQL_ARRAY) {
                                auto [preview, inserted] = arrays.try_emplace(i);
                                if (inserted) preview->second = describeArray(metadata, limits.maxCellBytes);
                                row << array(id, preview->second, limits.maxCellBytes, out, cancel);
                            } else {
                                row << blob(id, metadata.sqlsubtype == 1, limits.maxCellBytes, out, cancel);
                            }
                        } else {
                            unsigned short length;
                            std::memcpy(&length, field.bytes.constData(), sizeof(length));
                            if (length > metadata.sqllen) native::fail("Firebird 文本结果长度无效");
                            out.cellTruncated |= length > limits.maxCellBytes;
                            row << QString::fromUtf8(field.bytes.constData() + sizeof(length), qMin<int>(length, limits.maxCellBytes));
                        }
                    }
                    if (!collector.add(std::move(row))) break;
                    if (preview_) preview_(out);
                    if (procedureRow) break;
                }
                if (!cancel->load() && out.columns.isEmpty()) out.affectedRows = affectedRows(statement);
            }
            out.cancelled = cancel->load();
            if (implicit) finish(!out.cancelled);
        } catch (const std::exception &error) {
            out.cancelled = cancel->load();
            if (!out.cancelled) out.error = QString::fromUtf8(error.what());
            if (implicit && transaction_) {
                try { finish(false); } catch (...) { usable_ = false; }
            }
        }
        return out;
    }
};
}
NamespaceResult changeFirebirdDatabase(const ConnectionProfile& profile, const QString& charset,
                                       bool create, const Cancellation& cancel) {
    NamespaceResult result;
    try {
        if (profile.readOnly || profile.http.enabled) native::fail("Firebird 数据库操作需要可写的远程连接。");
        if (cancel->load()) { result.cancelled = true; return result; }
        auto transport = profile;
        const auto tunnel = profile.ssh.enabled ? openSshTunnel(profile) : nullptr;
        if (tunnel) {
            transport.transportHost = "127.0.0.1";
            transport.transportPort = tunnel->port();
        }
        const auto address = firebirdAddress(transport);
        auto dpb = firebirdDpb(transport);
        auto clearDpb = qScopeGuard([&] { dpb.fill(char(0)); });
        ISC_STATUS_ARRAY status{};
        isc_db_handle handle = 0;
        const auto release = qScopeGuard([&] {
            if (handle) {
                ISC_STATUS_ARRAY ignored{};
                isc_detach_database(ignored, &handle);
            }
        });
        if (cancel->load()) { result.cancelled = true; return result; }
        if (create) {
            dpbString(dpb, isc_dpb_set_db_charset, charset.toUtf8());
            dpbByte(dpb, isc_dpb_sql_dialect, 3);
            dpbByte(dpb, isc_dpb_overwrite, 0);
            check(isc_create_database(status, short(address.size()), address.constData(), &handle,
                                      short(dpb.size()), dpb.constData(), 0), status);
        } else {
            check(isc_attach_database(status, short(address.size()), address.constData(), &handle,
                                      short(dpb.size()), dpb.constData()), status);
            dpb.fill(char(0));
            if (cancel->load()) { result.cancelled = true; return result; }
            const auto removed = isc_drop_database(status, &handle);
            if (removed == isc_drdb_completed_with_errs) {
                result.partial = true;
                result.error = firebirdError(status);
                return result;
            }
            check(removed, status);
        }
        result.applied = true;
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
        if (!profile.password.isEmpty()) result.error.replace(profile.password,"[已隐藏]");
    }
    return result;
}

std::unique_ptr<Database> connectFirebird(const ConnectionProfile &profile) {
    return std::make_unique<FirebirdDatabase>(profile);
}
}
