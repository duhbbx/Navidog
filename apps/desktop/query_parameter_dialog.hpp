#pragma once

#include "quesail/query_parameters.hpp"

class QWidget;
namespace quesail::ui {
std::optional<QVector<QVariant>> promptQueryParameters(QWidget*, const QVector<QueryParameter>&);
}
