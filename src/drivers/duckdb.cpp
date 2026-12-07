#include "quesail/database.hpp"
#include "collector.hpp"
#include "cancel_watch.hpp"
#include <duckdb.h>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <mutex>
#include <cstring>
#include <utility>
#include <vector>

namespace quesail {
namespace {
struct Instance {
    duckdb_database handle = nullptr;
    ~Instance() { duckdb_close(&handle); }
};
std::shared_ptr<Instance> openInstance(const ConnectionProfile& profile) {
    static std::mutex mutex;
    static QHash<QString, std::weak_ptr<Instance>> instances;
    const auto path = QFileInfo(profile.database).canonicalFilePath();
    if (path.isEmpty()) native::fail("请选择已存在的 DuckDB 文件");
    std::lock_guard lock(mutex);
    const auto key = path + QChar(0x1f) + (profile.readOnly ? "ro" : "rw");
    if (auto active = instances.value(key).lock()) return active;
    for (auto it = instances.begin(); it != instances.end();)
        if (it.value().expired()) it = instances.erase(it); else ++it;
    auto instance = std::make_shared<Instance>();
    duckdb_config config = nullptr;
    if (duckdb_create_config(&config) != DuckDBSuccess) native::fail("无法创建 DuckDB 配置");
    if (duckdb_set_config(config, "access_mode", profile.readOnly ? "READ_ONLY" : "READ_WRITE") != DuckDBSuccess ||
        duckdb_set_config(config, "autoinstall_known_extensions", "false") != DuckDBSuccess ||
        duckdb_set_config(config, "autoload_known_extensions", "false") != DuckDBSuccess) {
        duckdb_destroy_config(&config);
        native::fail("无法应用 DuckDB 文件及扩展配置");
    }
    char* error = nullptr;
    auto opened = duckdb_open_ext(QFile::encodeName(path).constData(), &instance->handle, config, &error);
    duckdb_destroy_config(&config);
    if (opened != DuckDBSuccess) {
        const auto message = error ? QString::fromUtf8(error) : QString("无法打开 DuckDB 数据库");
        duckdb_free(error);
        native::fail(message);
    }
    duckdb_free(error);
    instances.insert(key, instance);
    return instance;
}
struct Result {
    duckdb_result value{};
    ~Result() { duckdb_destroy_result(&value); }
};
struct Prepared {
    duckdb_prepared_statement value = nullptr;
    ~Prepared() { duckdb_destroy_prepare(&value); }
};

struct Chunk {
    duckdb_data_chunk value = nullptr;
    ~Chunk() { if (value) duckdb_destroy_data_chunk(&value); }
};
struct Column {
    duckdb_logical_type type;
    duckdb_type kind;
    Column(duckdb_result &result, idx_t index)
        : type(duckdb_column_logical_type(&result, index)), kind(duckdb_column_type(&result, index)) {}
    QString scalarTypeName() const {
        switch (kind) {
        case DUCKDB_TYPE_BOOLEAN: return "BOOLEAN";
        case DUCKDB_TYPE_TINYINT: return "TINYINT";
        case DUCKDB_TYPE_SMALLINT: return "SMALLINT";
        case DUCKDB_TYPE_INTEGER: return "INTEGER";
        case DUCKDB_TYPE_BIGINT: return "BIGINT";
        case DUCKDB_TYPE_UTINYINT: return "UTINYINT";
        case DUCKDB_TYPE_USMALLINT: return "USMALLINT";
        case DUCKDB_TYPE_UINTEGER: return "UINTEGER";
        case DUCKDB_TYPE_UBIGINT: return "UBIGINT";
        case DUCKDB_TYPE_HUGEINT: return "HUGEINT";
        case DUCKDB_TYPE_UHUGEINT: return "UHUGEINT";
        case DUCKDB_TYPE_FLOAT: return "FLOAT";
        case DUCKDB_TYPE_DOUBLE: return "DOUBLE";
        case DUCKDB_TYPE_DATE: return "DATE";
        case DUCKDB_TYPE_TIME: return "TIME";
        case DUCKDB_TYPE_TIME_TZ: return "TIME WITH TIME ZONE";
        case DUCKDB_TYPE_TIMESTAMP: return "TIMESTAMP";
        case DUCKDB_TYPE_TIMESTAMP_TZ: return "TIMESTAMP WITH TIME ZONE";
        case DUCKDB_TYPE_TIMESTAMP_S: return "TIMESTAMP_S";
        case DUCKDB_TYPE_TIMESTAMP_MS: return "TIMESTAMP_MS";
        case DUCKDB_TYPE_TIMESTAMP_NS: return "TIMESTAMP_NS";
        case DUCKDB_TYPE_INTERVAL: return "INTERVAL";
        case DUCKDB_TYPE_VARCHAR: return "VARCHAR";
        case DUCKDB_TYPE_BLOB: return "BLOB";
        case DUCKDB_TYPE_DECIMAL:
            return QString("DECIMAL(%1,%2)").arg(duckdb_decimal_width(type)).arg(duckdb_decimal_scale(type));
        default: return {};
        }
    }
    ~Column() { duckdb_destroy_logical_type(&type); }
    Column(const Column &) = delete;
    Column(Column &&other) noexcept : type(std::exchange(other.type, nullptr)), kind(other.kind) {}
};

template<typename T> T vectorValue(const void *data, idx_t row) {
    T value;
    std::memcpy(&value, static_cast<const char *>(data) + sizeof(T) * row, sizeof(T));
    return value;
}

duckdb_value scalar(const Column &column, const void *data, idx_t row) {
    switch (column.kind) {
    case DUCKDB_TYPE_BOOLEAN: return duckdb_create_bool(vectorValue<bool>(data, row));
    case DUCKDB_TYPE_TINYINT: return duckdb_create_int8(vectorValue<int8_t>(data, row));
    case DUCKDB_TYPE_SMALLINT: return duckdb_create_int16(vectorValue<int16_t>(data, row));
    case DUCKDB_TYPE_INTEGER: return duckdb_create_int32(vectorValue<int32_t>(data, row));
    case DUCKDB_TYPE_BIGINT: return duckdb_create_int64(vectorValue<int64_t>(data, row));
    case DUCKDB_TYPE_UTINYINT: return duckdb_create_uint8(vectorValue<uint8_t>(data, row));
    case DUCKDB_TYPE_USMALLINT: return duckdb_create_uint16(vectorValue<uint16_t>(data, row));
    case DUCKDB_TYPE_UINTEGER: return duckdb_create_uint32(vectorValue<uint32_t>(data, row));
    case DUCKDB_TYPE_UBIGINT: return duckdb_create_uint64(vectorValue<uint64_t>(data, row));
    case DUCKDB_TYPE_HUGEINT: return duckdb_create_hugeint(vectorValue<duckdb_hugeint>(data, row));
    case DUCKDB_TYPE_UHUGEINT: return duckdb_create_uhugeint(vectorValue<duckdb_uhugeint>(data, row));
    case DUCKDB_TYPE_FLOAT: return duckdb_create_float(vectorValue<float>(data, row));
    case DUCKDB_TYPE_DOUBLE: return duckdb_create_double(vectorValue<double>(data, row));
    case DUCKDB_TYPE_DATE: return duckdb_create_date(vectorValue<duckdb_date>(data, row));
    case DUCKDB_TYPE_TIME: return duckdb_create_time(vectorValue<duckdb_time>(data, row));
    case DUCKDB_TYPE_TIME_TZ: return duckdb_create_time_tz_value(vectorValue<duckdb_time_tz>(data, row));
    case DUCKDB_TYPE_TIMESTAMP: return duckdb_create_timestamp(vectorValue<duckdb_timestamp>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_TZ: return duckdb_create_timestamp_tz(vectorValue<duckdb_timestamp>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_S: return duckdb_create_timestamp_s(vectorValue<duckdb_timestamp_s>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_MS: return duckdb_create_timestamp_ms(vectorValue<duckdb_timestamp_ms>(data, row));
    case DUCKDB_TYPE_TIMESTAMP_NS: return duckdb_create_timestamp_ns(vectorValue<duckdb_timestamp_ns>(data, row));
    case DUCKDB_TYPE_INTERVAL: return duckdb_create_interval(vectorValue<duckdb_interval>(data, row));
    case DUCKDB_TYPE_DECIMAL: {
        auto lower = [](int64_t value) { return duckdb_hugeint{uint64_t(value), value < 0 ? -1 : 0}; };
        duckdb_hugeint value;
        switch (duckdb_decimal_internal_type(column.type)) {
        case DUCKDB_TYPE_SMALLINT: value = lower(vectorValue<int16_t>(data, row)); break;
        case DUCKDB_TYPE_INTEGER: value = lower(vectorValue<int32_t>(data, row)); break;
        case DUCKDB_TYPE_BIGINT: value = lower(vectorValue<int64_t>(data, row)); break;
        case DUCKDB_TYPE_HUGEINT: value = vectorValue<duckdb_hugeint>(data, row); break;
        default: return nullptr;
        }
        return duckdb_create_decimal({duckdb_decimal_width(column.type), duckdb_decimal_scale(column.type), value});
    }
    default: return nullptr;
    }
}

QVariant cell(const Column &column, duckdb_vector vector, idx_t row, native::Collector &collector) {
    const auto *validity = duckdb_vector_get_validity(vector);
    if (validity && !duckdb_validity_row_is_valid(const_cast<uint64_t *>(validity), row)) return {};
    const auto *data = duckdb_vector_get_data(vector);
    const auto length = [&](auto size) {
        collector.result.cellTruncated |= size > decltype(size)(collector.limits.maxCellBytes);
        return int(qMin(size, decltype(size)(collector.limits.maxCellBytes)));
    };
    if (column.kind == DUCKDB_TYPE_VARCHAR || column.kind == DUCKDB_TYPE_BLOB) {
        auto value = vectorValue<duckdb_string_t>(data, row);
        const auto size = length(duckdb_string_t_length(value));
        const auto *bytes = duckdb_string_t_data(&value);
        return column.kind == DUCKDB_TYPE_BLOB ? QVariant(QByteArray(bytes, size)) : QVariant(QString::fromUtf8(bytes, size));
    }
    auto value = scalar(column, data, row);
    if (!value) return QString("请转换为 VARCHAR 查看此类型");
    auto *text = duckdb_value_to_string(value);
    duckdb_destroy_value(&value);
    const auto result = text ? QString::fromUtf8(text, length(std::strlen(text))) : QString{};
    duckdb_free(text);
    return result;
}

class DuckDatabase final : public Database {
    std::shared_ptr<Instance> instance_;
    duckdb_connection connection_ = nullptr;
    bool active_ = false;

public:
    explicit DuckDatabase(const ConnectionProfile& profile) : instance_(openInstance(profile)) {
        if (duckdb_connect(instance_->handle, &connection_) != DuckDBSuccess) native::fail("无法创建 DuckDB 会话");
    }
    ~DuckDatabase() override { duckdb_disconnect(&connection_); }
    QString serverVersion() override { return QString::fromUtf8(duckdb_library_version()); }
    TransactionState transactionState() const override { return active_ ? TransactionState::Active : TransactionState::Idle; }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }
    QueryResult executeBound(const QString& text, const QVector<QVariant>& args, QueryLimits limits,
                             const Cancellation& cancel) override {
        native::validate(text, sql::Dialect::PostgreSQL);
        native::Collector collector(limits);
        auto& out = collector.result;
        if (cancel->load()) { out.cancelled = true; return out; }
        native::CancelWatch watch(cancel, [this] { duckdb_interrupt(connection_); });
        const auto bytes = text.toUtf8();
        Prepared prepared;
        if (duckdb_prepare(connection_, bytes.constData(), &prepared.value) != DuckDBSuccess) {
            out.error = QString::fromUtf8(duckdb_prepare_error(prepared.value));
            out.cancelled = cancel->load();
            return out;
        }
        if (duckdb_nparams(prepared.value) != idx_t(args.size())) { out.error = "DuckDB 参数数量不匹配"; return out; }
        for (int i = 0; i < args.size(); ++i) {
            const auto& value = args.at(i);
            const auto index = idx_t(i + 1);
            duckdb_state bound;
            if (!value.isValid() || value.isNull()) bound = duckdb_bind_null(prepared.value, index);
            else if (value.userType() == QMetaType::QByteArray) {
                const auto data = value.toByteArray();
                bound = duckdb_bind_blob(prepared.value, index, data.constData(), data.size());
            } else if (value.userType() == QMetaType::Bool) {
                bound = duckdb_bind_boolean(prepared.value, index, value.toBool());
            } else if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong) {
                bound = duckdb_bind_int64(prepared.value, index, value.toLongLong());
            } else if (value.userType() == QMetaType::Double) {
                bound = duckdb_bind_double(prepared.value, index, value.toDouble());
            } else {
                const auto data = value.toString().toUtf8();
                bound = duckdb_bind_varchar_length(prepared.value, index, data.constData(), data.size());
            }
            if (bound != DuckDBSuccess) { out.error = "无法绑定 DuckDB 参数"; return out; }
        }
        Result result;
        if (duckdb_execute_prepared_streaming(prepared.value, &result.value) != DuckDBSuccess) {
            out.error = QString::fromUtf8(duckdb_result_error(&result.value));
            out.cancelled = cancel->load();
            return out;
        }
        const auto command = text.simplified().section(' ', 0, 0).remove(';').toUpper();
        if (command == "BEGIN" || command == "START") active_ = true;
        else if (command == "COMMIT" || command == "ROLLBACK" || command == "END") active_ = false;
        out.affectedRows = duckdb_rows_changed(&result.value);
        const auto columns = duckdb_column_count(&result.value);
        if (columns > 4096) { out.error = "DuckDB 结果列数超出上限"; return out; }
        for (idx_t c = 0; c < columns; ++c) out.columns << QString::fromUtf8(duckdb_column_name(&result.value, c));
        if (duckdb_result_return_type(result.value) != DUCKDB_RESULT_TYPE_QUERY_RESULT) {
            out.columns.clear();
            return out;
        }
        std::vector<Column> metadata;
        metadata.reserve(columns);
        for (idx_t c = 0; c < columns; ++c) {
            const auto& column=metadata.emplace_back(result.value,c);
            out.columnTypes<<column.scalarTypeName();
        }
        while (!cancel->load() && !out.truncated) {
            Chunk chunk{duckdb_fetch_chunk(result.value)};
            if (!chunk.value) break;
            const auto count = duckdb_data_chunk_get_size(chunk.value);
            for (idx_t r = 0; r < count && !cancel->load(); ++r) {
                if (out.rows.size() >= limits.maxRows) { out.truncated = true; break; }
                QVector<QVariant> row;
                row.reserve(int(columns));
                for (idx_t c = 0; c < columns; ++c)
                    row << cell(metadata[c], duckdb_data_chunk_get_vector(chunk.value, c), r, collector);
                if (!collector.add(std::move(row))) break;
                if (preview_) preview_(out);
            }
        }
        if (const auto *error = duckdb_result_error(&result.value); error && !cancel->load()) out.error = QString::fromUtf8(error);
        out.cancelled = cancel->load();
        return out;
    }
};
}
QString duckDbClientVersion() { return QString::fromUtf8(duckdb_library_version()); }

std::unique_ptr<Database> connectDuckDb(const ConnectionProfile& profile) {
    return std::make_unique<DuckDatabase>(profile);
}
}
