#pragma once
#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <QObject>
#include <QTimer>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

struct SqlEditorDiagnostic {
  int begin = 0, end = 0; // UTF-16 document positions, half-open
  QString message;
  bool error = true;
  bool metadata = false;
  bool safety = false;
  bool warning = false;
};
struct SqlCheckResult {
  QVector<SqlEditorDiagnostic> diagnostics;
  QString status;
};
Q_DECLARE_METATYPE(SqlCheckResult)
QVector<SqlEditorDiagnostic> querySafetyMarks(const QVector<quesail::QuerySafetyFinding>&,
    const quesail::QuerySafetyPolicy&, bool live = false);

// Local compiler only: no driver, metadata connection or SQL execution.
SqlCheckResult checkEditorSql(const QString &, quesail::DatabaseKind,
                              const QString &database, const QString &schema,
                              const std::shared_ptr<std::atomic_bool> &cancel,
                              quesail::MetadataSnapshotPtr snapshot = {},
                              bool calciteExtensions=false, quesail::sql::compiler::ServerVersionOptions versions = {});
class SqlDiagnosticController final : public QObject {
  Q_OBJECT
public:
  SqlDiagnosticController(std::function<QString()> source, QObject *parent);
  ~SqlDiagnosticController() override;
  void setContext(quesail::DatabaseKind, const QString &database,
                  const QString &schema, bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions = {});
  void invalidate();
  void setSuspended(bool suspended);
  void setMetadataSnapshot(quesail::MetadataSnapshotPtr);
  void setQuerySafetyPolicy(const quesail::QuerySafetyPolicy&);
signals:
  void updated(const SqlCheckResult &);

private:
  void launch();
  std::function<QString()> source_;
  QTimer timer_, expiry_;
  quesail::MetadataSnapshotPtr snapshot_;
  quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
  QString database_, schema_;
  bool calciteExtensions_ = false;
  quesail::sql::compiler::ServerVersionOptions serverVersions_;
  quint64 revision_ = 0;
  bool running_ = false;
  std::shared_ptr<std::atomic_bool> cancel_;
  bool suspended_ = false;
  quesail::QuerySafetyPolicy safety_;
};
