#include "result_model.hpp"
#include <QColor>
#include <algorithm>
#include <cmath>

namespace {
using Operator = ResultModel::FilterOperator;

bool isNull(const QVariant& cell) { return !cell.isValid() || cell.isNull(); }

bool matches(const QVariant& value, const ResultModel::Filter& filter) {
    if (filter.op == Operator::IsNull) return isNull(value);
    if (filter.op == Operator::IsNotNull) return !isNull(value);
    if (isNull(value)) return false;
    const auto text = value.userType() == QMetaType::QByteArray
        ? QString::fromLatin1(value.toByteArray().toHex()) : value.toString();
    switch (filter.op) {
    case Operator::Contains: return text.contains(filter.text, Qt::CaseInsensitive);
    case Operator::Equals: return text.compare(filter.text, Qt::CaseInsensitive) == 0;
    case Operator::StartsWith: return text.startsWith(filter.text, Qt::CaseInsensitive);
    default: return false;
    }
}

struct Number {
    bool negative = false;
    quint64 whole = 0;
    std::optional<double> real;
};

std::optional<Number> number(const QVariant& value) {
    switch (value.userType()) {
    case QMetaType::Bool:
    case QMetaType::UChar:
    case QMetaType::UShort:
    case QMetaType::UInt:
    case QMetaType::ULong:
    case QMetaType::ULongLong:
        return Number{false, value.toULongLong(), {}};
    case QMetaType::SChar:
    case QMetaType::Char:
    case QMetaType::Short:
    case QMetaType::Int:
    case QMetaType::Long:
    case QMetaType::LongLong: {
        const auto signedValue = value.toLongLong();
        return Number{signedValue < 0, signedValue < 0 ? 0 - quint64(signedValue) : quint64(signedValue), {}};
    }
    case QMetaType::Double:
    case QMetaType::Float: {
        const auto real = value.toDouble();
        if (std::isnan(real)) return {};
        return Number{real < 0, 0, std::abs(real)};
    }
    default:
        return {};
    }
}

template <typename T>
int compare(T a, T b) { return a < b ? -1 : a > b ? 1 : 0; }

int compareMagnitude(const Number& a, const Number& b) {
    if (!a.real && !b.real) return compare(a.whole, b.whole);
    if (a.real && b.real) return compare(*a.real, *b.real);
    if (b.real) return -compareMagnitude(b, a);
    // Compare the integer part without rounding a 64-bit SQL integer to double.
    if (*a.real >= 0x1p64) return 1;
    const auto floor = quint64(*a.real);
    const auto order = compare(floor, b.whole);
    return order != 0 ? order : (*a.real > double(floor) ? 1 : 0);
}

int compareValues(const QVariant& a, const QVariant& b, Qt::SortOrder direction) {
    // Missing values remain last for either direction.
    if (isNull(a) || isNull(b)) return compare(isNull(a), isNull(b));
    const auto left = number(a), right = number(b);
    int order;
    if (left && right) {
        order = left->negative != right->negative ? compare(right->negative, left->negative)
            : (left->negative ? -1 : 1) * compareMagnitude(*left, *right);
    } else if (left || right) {
        order = compare(bool(right), bool(left));
    } else if (a.userType() == QMetaType::QByteArray || b.userType() == QMetaType::QByteArray) {
        if (a.userType() == b.userType()) order = a.toByteArray().compare(b.toByteArray());
        else order = compare(a.userType() == QMetaType::QByteArray, b.userType() == QMetaType::QByteArray);
    } else {
        const auto first = a.toString(), second = b.toString();
        order = first.compare(second, Qt::CaseInsensitive);
        if (order == 0) order = first.compare(second, Qt::CaseSensitive);
    }
    return direction == Qt::AscendingOrder ? (order < 0 ? -1 : order > 0 ? 1 : 0) :
        (order < 0 ? 1 : order > 0 ? -1 : 0);
}
} // namespace

QVariant ResultModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rowCount() || index.column() >= columnCount()) return {};
    const auto row = hasView() ? displayRows_.at(index.row()) : index.row();
    const auto value = result_.rows[row].value(index.column());
    if(role==Qt::UserRole)return value;
    const bool null = !value.isValid() || value.isNull();
    if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
        if (null) return QString("NULL");
        if (value.userType() == QMetaType::QByteArray) return QString("[BLOB: %1 bytes]").arg(value.toByteArray().size());
        auto text = value.toString();
        const int max = role == Qt::ToolTipRole ? 1024 : 150;
        return text.size() > max ? text.left(max) + "…" : text;
    }
    if (role == Qt::ForegroundRole && null) return QColor("#8291a1");
    if (role == Qt::TextAlignmentRole) {
        const auto type = value.userType();
        return int((type == QMetaType::LongLong || type == QMetaType::Int || type == QMetaType::Double ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    }
    return {};
}
QVariant ResultModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if(orientation==Qt::Horizontal && role==Qt::UserRole)return result_.columns.value(section);
    if(orientation==Qt::Horizontal && role==Qt::ToolTipRole)return result_.columns.value(section)+(result_.columnTypes.value(section).isEmpty()?QString{}:"\n"+result_.columnTypes.value(section));
    if (role != Qt::DisplayRole) return {};
    return orientation == Qt::Horizontal ? QVariant(result_.columns.value(section)+(result_.columnTypes.value(section).isEmpty()?QString{}:"\n"+result_.columnTypes.value(section))) : QVariant(section + 1);
}
void ResultModel::setResult(navidog::QueryResult result) {
    beginResetModel();
    result_ = std::move(result);
    filter_.reset();
    whereFilter_.clear();
    whereRows_.clear();
    sort_.clear();
    displayRows_.clear();
    endResetModel();
}

navidog::QueryResult ResultModel::displayedResult() const {
    if (!hasView()) return result_;
    auto result = result_;
    result.rows.clear();
    result.rows.reserve(displayRows_.size());
    for (const int row : displayRows_)
        result.rows << result_.rows[row];
    return result;
}

void ResultModel::setSortColumn(int column, Qt::SortOrder order, bool append) {
    if (column < -1 || column >= columnCount()) return;
    beginResetModel();
    if (!append || column == -1) sort_.clear();
    if (column >= 0) {
        const auto previous = std::find_if(sort_.begin(), sort_.end(), [column](const auto& entry) {
            return entry.column == column;
        });
        if (previous == sort_.end()) sort_ << SortColumn{column, order};
        else previous->order = order;
    }
    rebuildView();
    endResetModel();
}

void ResultModel::setFilter(std::optional<Filter> filter) {
    if (filter && (filter->column < 0 || filter->column >= columnCount())) return;
    beginResetModel();
    filter_ = std::move(filter);
    whereFilter_.clear();
    whereRows_.clear();
    rebuildView();
    endResetModel();
}

void ResultModel::setWhereFilter(QString expression, QVector<int> rows) {
    if (std::any_of(rows.cbegin(), rows.cend(), [&](int row) { return row < 0 || row >= result_.rows.size(); }))
        return;
    beginResetModel();
    filter_.reset();
    whereFilter_ = std::move(expression);
    whereRows_ = std::move(rows);
    rebuildView();
    endResetModel();
}

void ResultModel::rebuildView() {
    displayRows_.clear();
    if (!hasView()) return;
    if (!whereFilter_.isEmpty()) {
        displayRows_ = whereRows_;
    } else {
        displayRows_.reserve(result_.rows.size());
        for (int row = 0; row < result_.rows.size(); ++row)
            if (!filter_ || matches(result_.rows[row].value(filter_->column), *filter_))
                displayRows_ << row;
    }
    if (sort_.isEmpty()) return;
    std::stable_sort(displayRows_.begin(), displayRows_.end(), [&](int a, int b) {
        for (const auto& sort : sort_) {
            const auto order = compareValues(result_.rows[a].value(sort.column),
                                             result_.rows[b].value(sort.column), sort.order);
            if (order != 0) return order < 0;
        }
        return false;
    });
}

void ResultModel::appendPreview(const navidog::QueryResult &batch) {
    if (batch.rows.isEmpty()) return;
    if (hasView()) {
        beginResetModel();
        result_.rows += batch.rows;
        result_.cachedBytes += batch.cachedBytes;
        rebuildView();
        endResetModel();
        return;
    }
    const auto first = rowCount();
    beginInsertRows({}, first, first + int(batch.rows.size()) - 1);
    result_.rows += batch.rows;
    result_.cachedBytes += batch.cachedBytes;
    endInsertRows();
}

void ResultModel::finishPreview(const navidog::QueryResult &result) {
    const auto oldCount = result_.rows.size();
    if (result_.columns != result.columns || oldCount > result.rows.size()) {
        setResult(result);
        return;
    }
    if (hasView()) {
        beginResetModel();
        result_ = result;
        whereFilter_.clear();
        whereRows_.clear();
        rebuildView();
        endResetModel();
        return;
    }
    if (oldCount < result.rows.size())
        beginInsertRows({}, oldCount, int(result.rows.size()) - 1);
    result_ = result;
    if (oldCount < result.rows.size())
        endInsertRows();
}
