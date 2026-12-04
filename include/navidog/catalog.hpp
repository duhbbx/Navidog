#pragma once
#include "database.hpp"
namespace navidog {
// Names are separate components; a dot inside a quoted identifier is never
// split.
struct CatalogNode {
  QString kind = "connection", name, database, schema, object, key, detail;
  bool expandable = true;
  QVariantMap tableProperties;
  QString comment;
};
// Display overload identity consistently in the tree and object list.
QString catalogNodeLabel(const CatalogNode&);
struct CatalogTableField {
  enum class Format { Text, Number, Bytes };
  const char* key;
  const char* label;
  Format format = Format::Text;
  int listWidth = 0;
};
const QVector<CatalogTableField>& catalogTableFields();
QString catalogTableValue(const CatalogTableField&, const QVariant&, bool exactBytes = false);
struct CatalogResult {
  QString serverVersion;
  DatabaseVersion detectedVersion = DatabaseVersion::Unknown;
  QVector<CatalogNode> nodes;
  QString error;
  bool truncated = false, cancelled = false;
};
CatalogResult loadCatalog(Database &, const ConnectionProfile &,
                          const CatalogNode &, const Cancellation &);
struct CatalogChildCount {
  int count = -1; // Unavailable.
  bool truncated = false;
};
QVector<CatalogChildCount> countCatalogChildren(Database &, const ConnectionProfile &,
                                               const QVector<CatalogNode> &, bool showSystemObjects,
                                               const Cancellation &);
bool isSystemCatalogNode(DatabaseKind, const CatalogNode &);
QString quoteIdentifier(QString, navidog::DatabaseKind driver);
QString previewSql(const ConnectionProfile &, const CatalogNode &);
QString definitionSql(const ConnectionProfile &, const CatalogNode &);
} // namespace navidog
Q_DECLARE_METATYPE(navidog::CatalogNode)
Q_DECLARE_METATYPE(navidog::CatalogResult)
Q_DECLARE_METATYPE(navidog::CatalogChildCount)
