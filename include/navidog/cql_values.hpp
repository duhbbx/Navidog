#pragma once

#include <QString>
#include <QVariant>

namespace navidog {
QString cqlValueSql(const QVariant&, const QString& type);
}
