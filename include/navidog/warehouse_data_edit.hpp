#pragma once

#include "data_edit.hpp"

namespace navidog {
QString warehouseValueSql(const QVariant&, const TableColumn&);
bool sparkWritableTable(const TableDefinition&);
QString sparkRowIdentitySql();
QString sparkMergeEditsSql(const ConnectionProfile&, const TableDefinition&, const QVector<DataRowChange>&);
DataCommitResult commitSparkDataChanges(const ConnectionProfile&, const TableDefinition&,
                                       const QVector<DataRowChange>&, const Cancellation&);
bool hiveWritableTable(const TableDefinition&);
QString hiveRowIdentitySql();
QString hiveMergeEditsSql(const ConnectionProfile&, const TableDefinition&, const QVector<DataRowChange>&);
DataCommitResult commitHiveDataChanges(const ConnectionProfile&, const TableDefinition&,
                                      const QVector<DataRowChange>&, const Cancellation&);
}
