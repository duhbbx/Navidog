#pragma once
#include "quesail/types.hpp"
#include <QAbstractTableModel>

class ResultModel final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    enum class FilterOperator { Contains, Equals, StartsWith, IsNull, IsNotNull };
    struct Filter {
        int column = -1;
        FilterOperator op = FilterOperator::Contains;
        QString text;
    };
    struct SortColumn {
        int column = -1;
        Qt::SortOrder order = Qt::AscendingOrder;
    };
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : hasView() ? displayRows_.size() : result_.rows.size(); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : result_.columns.size(); }
    QVariant data(const QModelIndex&, int role) const override;
    QVariant headerData(int, Qt::Orientation, int role) const override;
    void appendPreview(const quesail::QueryResult &);
    void finishPreview(const quesail::QueryResult &);
    void setResult(quesail::QueryResult result);
    const quesail::QueryResult& result() const { return result_; }
    int sourceRow(int row) const { return hasView() ? displayRows_.at(row) : row; }
    quesail::QueryResult displayedResult() const;
    const QVector<SortColumn>& sortColumns() const { return sort_; }
    const std::optional<Filter>& filter() const { return filter_; }
    const QString& whereFilter() const { return whereFilter_; }
    void setSortColumn(int column, Qt::SortOrder order, bool append = false);
    void setFilter(std::optional<Filter>);
    void setWhereFilter(QString, QVector<int>);
    bool hasFilter() const { return filter_.has_value() || !whereFilter_.isEmpty(); }
    bool hasView() const { return hasFilter() || !sort_.isEmpty(); }
private:
    void rebuildView();
    quesail::QueryResult result_;
    std::optional<Filter> filter_;
    QString whereFilter_;
    QVector<int> whereRows_;
    QVector<SortColumn> sort_;
    QVector<int> displayRows_;
};
