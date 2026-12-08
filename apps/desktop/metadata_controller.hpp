#pragma once

#include "quesail/metadata_cache.hpp"
#include <QHash>
#include <QObject>
#include <QTimer>

class QTabWidget;
class SqlEditor;
class WorkspacePane;
namespace quesail {
class QueryService;
}

class MetadataController final : public QObject {
public:
  MetadataController(quesail::QueryService &, QTabWidget &,
                     const QVector<quesail::ConnectionProfile> &,
                     const QString &cachePath, bool autoRefresh);

  void updateContext(WorkspacePane &);
  void setAutoRefreshEnabled(bool enabled);
  quesail::MetadataSnapshotPtr snapshot(const quesail::ConnectionProfile &,
                                        const QString &database,
                                        const QString &schema) const;
  quesail::MetadataSnapshotPtr assistantSnapshot(const quesail::ConnectionProfile &,
                                                  const QString &database, const QString &schema) const;
  bool requestAssistantObjects(const quesail::ConnectionProfile &, const QString &database, const QString &schema);
  void removeProfile(const QString &id);
  void invalidate(const QString &id, const QString &database);

private:
  struct Context {
    SqlEditor *editor = nullptr;
    const quesail::ConnectionProfile *profile = nullptr;
    QString key, database, schema;
    bool sessionLocal = false;
  };
  struct Request {
    QString key, profileId, database;
    bool refresh;
  };
  struct CacheEntry {
    QString profileId;
    quesail::MetadataSnapshotPtr snapshot;
    qint64 retryAt = 0;
    int failures = 0;
  };

  quesail::QueryService &service_;
  QTabWidget &tabs_;
  const QVector<quesail::ConnectionProfile> &profiles_;
  bool autoRefresh_;
  QTimer refreshDelay_, refreshTimer_;
  QHash<QString, Request> requests_;
  QHash<QString, CacheEntry> cache_;
  QStringList snapshotOrder_;

  Context contextFor(const WorkspacePane &) const;
  quesail::MetadataSnapshotPtr snapshot(const QString &key) const;
  WorkspacePane *currentPane() const;
  bool transactionOpen(const QString &id, const QString &database) const;
  bool request(const Context &, bool refresh);
  void complete(const QString &requestId, const quesail::MetadataResult &);
  void evictSnapshots();
  void publish(const QString &key, const QString &profileId,
               const quesail::MetadataResult *refreshResult = nullptr);
  void updateEditorSnapshots(const Context &);
  QVector<quesail::MetadataSnapshotPtr> relatedSnapshots(const Context &) const;
  void editorChanged();
  void scheduleRefresh();
  void refreshCurrent();
};
