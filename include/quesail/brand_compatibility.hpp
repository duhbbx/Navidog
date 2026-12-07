#pragma once
#include <QByteArray>
#include <QString>

namespace quesail {
// Storage, preferences and import identifiers from the preceding desktop
// product. Keep their values out of the current display and package names.
inline QString previousProductName() {
    return QString::fromLatin1(QByteArray::fromHex("4e617669646f67"));
}
inline bool acceptsProductFormat(const QString& name, const QString& suffix) {
    return name == QStringLiteral("quesail-") + suffix ||
           name == previousProductName().toLower() + '-' + suffix;
}
}
