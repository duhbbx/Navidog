#pragma once

#include <optional>
#include <string_view>

namespace navidog::sql::detail {
struct WarehouseQuotedToken {
    std::size_t payloadBegin, payloadEnd, end;
    bool identifier, raw, bytes, closed;
};

inline std::optional<WarehouseQuotedToken> warehouseQuotedToken(std::string_view sql, std::size_t start, bool google,
                                                                bool allowRaw = true) {
    if (start >= sql.size()) return {};
    auto pos = start;
    bool raw = false, bytes = false;
    while (pos < sql.size() && pos - start < (google ? 2u : 1u)) {
        const auto ch = sql[pos];
        if ((ch == 'r' || ch == 'R') && !raw && allowRaw) raw = true;
        else if (google && (ch == 'b' || ch == 'B') && !bytes) bytes = true;
        else break;
        ++pos;
    }
    if (pos == sql.size()) return {};
    const auto quote = sql[pos];
    const bool identifier = quote == '`' && pos == start;
    if (!identifier && quote != '\'' && quote != '"') return {};
    const bool triple = google && !identifier && sql.size() - pos >= 3 &&
        sql[pos + 1] == quote && sql[pos + 2] == quote;
    const auto width = triple ? 3u : 1u;
    const auto delimiter = sql.substr(pos, width);
    pos += width;
    const auto begin = pos;
    while (pos < sql.size()) {
        const auto ch = sql[pos];
        if (google && !triple && (ch == '\r' || ch == '\n')) break;
        if (sql.substr(pos, width) == delimiter) {
            if (!google && identifier && pos + 1 < sql.size() && sql[pos + 1] == quote) {
                pos += 2;
                continue;
            }
            return WarehouseQuotedToken{begin, pos, pos + width, identifier, raw, bytes, true};
        }
        if (ch == '\\' && (google || (!identifier && !raw)) && pos + 1 < sql.size()) {
            if (google && (sql[pos + 1] == '\r' || sql[pos + 1] == '\n') && (!triple || !raw)) break;
            pos += 2;
        } else {
            ++pos;
        }
    }
    return WarehouseQuotedToken{begin, pos, pos, identifier, raw, bytes, false};
}
} // namespace navidog::sql::detail
