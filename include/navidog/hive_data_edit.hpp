#pragma once

#include "data_edit.hpp"

namespace navidog {
QString hiveValueSql(const QVariant&, const TableColumn&);
bool hiveWritableTable(const TableDefinition&);
QString hiveRowIdentitySql();
QString hiveMergeEditsSql(const ConnectionProfile&, const TableDefinition&, const QVector<DataRowChange>&);
DataCommitResult commitHiveDataChanges(const ConnectionProfile&, const TableDefinition&,
                                      const QVector<DataRowChange>&, const Cancellation&);
}
