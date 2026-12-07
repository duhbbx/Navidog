#pragma once

#include <QString>
#include <QVariant>

namespace quesail {
QString cqlValueSql(const QVariant&, const QString& type);
}
