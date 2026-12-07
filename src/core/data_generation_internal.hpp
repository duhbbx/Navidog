#pragma once
#include "quesail/table_actions.hpp"

namespace quesail::generation {
void generateTable(Database&, const ConnectionProfile&, const TableTask&, const Cancellation&,
                   TableTaskResult&, const GenerationProgress&,
                   const std::function<QString(const QVariant&, DatabaseKind)>& literal,
                   const std::function<void()>& beginWrite = {});
}
