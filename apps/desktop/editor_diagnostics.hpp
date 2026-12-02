#pragma once
#include "navidog/database_types.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/query_safety.hpp"
#include "navidog/sql/compiler/compiler.hpp"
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
};
struct SqlCheckResult {
  QVector<SqlEditorDiagnostic> diagnostics;
  QString status;
};
Q_DECLARE_METATYPE(SqlCheckResult)
QVector<SqlEditorDiagnostic> querySafetyMarks(const QVector<navidog::QuerySafetyFinding>&,
    const navidog::QuerySafetyPolicy&, bool live = false);

// Local compiler only: no driver, metadata connection or SQL execution.
SqlCheckResult checkEditorSql(const QString &, navidog::DatabaseKind,
                              const QString &database, const QString &schema,
                              const std::shared_ptr<std::atomic_bool> &cancel,
                              navidog::MetadataSnapshotPtr snapshot = {},
                              bool calciteExtensions=false, std::optional<int> postgresMajor={}, bool mysqlLegacyLockPriority=false, std::optional<int> oracleMajor={},
                              std::optional<std::pair<int, int>> mariaDbVersion={},
                              std::optional<navidog::sql::compiler::MySqlVersion> mySqlVersion={},
                              std::optional<int> sqlServerMajor={});
class SqlDiagnosticController final : public QObject {
  Q_OBJECT
public:
  SqlDiagnosticController(std::function<QString()> source, QObject *parent);
  ~SqlDiagnosticController() override;
  void setContext(navidog::DatabaseKind, const QString &database,
                  const QString &schema, bool calciteExtensions, std::optional<int> postgresMajor={}, bool mysqlLegacyLockPriority=false, std::optional<int> oracleMajor={},
                              std::optional<std::pair<int, int>> mariaDbVersion={},
                              std::optional<navidog::sql::compiler::MySqlVersion> mySqlVersion={},
                              std::optional<int> sqlServerMajor={});
  void invalidate();
  void setSuspended(bool suspended);
  void setMetadataSnapshot(navidog::MetadataSnapshotPtr);
  void setQuerySafetyPolicy(const navidog::QuerySafetyPolicy&);
signals:
  void updated(const SqlCheckResult &);

private:
  void launch();
  std::function<QString()> source_;
  QTimer timer_, expiry_;
  navidog::MetadataSnapshotPtr snapshot_;
  navidog::DatabaseKind kind_ = navidog::DatabaseKind::Unknown;
  QString database_, schema_;
  bool calciteExtensions_ = false;
  std::optional<int> postgresMajor_;
  std::optional<std::pair<int, int>> mariaDbVersion_;
  std::optional<navidog::sql::compiler::MySqlVersion> mySqlVersion_;
  bool mysqlLegacyLockPriority_ = false;
  std::optional<int> oracleMajor_;
  std::optional<int> sqlServerMajor_;
  quint64 revision_ = 0;
  bool running_ = false;
  std::shared_ptr<std::atomic_bool> cancel_;
  bool suspended_ = false;
  navidog::QuerySafetyPolicy safety_;
};
