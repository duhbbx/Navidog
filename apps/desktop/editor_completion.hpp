#pragma once
#include "navidog/metadata_cache.hpp"
#include "navidog/sql/compiler/completion.hpp"
#include <QObject>
#include <QTimer>
#include <atomic>
#include <functional>
struct EditorCompletionItem {
  QString label, insertText, detail, kind;
  int begin = 0, end = 0, cursor = 0, selection = 0;
  QString comment;
};
struct EditorCompletionResult {
  QVector<EditorCompletionItem> items;
  bool explicitRequest = false;
  QString status;
};
Q_DECLARE_METATYPE(EditorCompletionResult)
// One active task per editor, two worker threads globally; context/revision
// changes cancel old work. No drivers or live catalog calls are used here.
class SqlCompletionController final : public QObject {
  Q_OBJECT
public:
  enum class Activation { Automatic, ColumnList, Manual };
  using Read = std::function<std::pair<QString, int>()>;
  SqlCompletionController(Read, QObject *parent = nullptr);
  ~SqlCompletionController() override;
  void setContext(navidog::DatabaseKind, const QString &, const QString &, bool calciteExtensions, navidog::sql::compiler::ServerVersionOptions versions = {});
  void setMetadataSnapshot(navidog::MetadataSnapshotPtr, QVector<navidog::MetadataSnapshotPtr> related);
  void invalidate();
  void setRedisKeys(QVector<QByteArray> keys) { redisKeys_ = std::move(keys); invalidate(); }
  void setSnippets(QVector<QPair<QString,QString>> items) { snippets_ = std::move(items); invalidate(); }
  void request(Activation = Activation::Automatic);
signals:
  void ready(const EditorCompletionResult &);
  void cleared();

private:
  Read read_;
  QVector<QPair<QString,QString>> snippets_;
  QTimer timer_;
  navidog::DatabaseKind kind_ = navidog::DatabaseKind::Unknown;
  QString database_, schema_;
  QVector<QByteArray> redisKeys_;
  navidog::MetadataSnapshotPtr metadata_;
  QVector<navidog::MetadataSnapshotPtr> related_;
  bool calciteExtensions_ = false;
  navidog::sql::compiler::ServerVersionOptions serverVersions_;
  std::uint64_t generation_ = 0;
  bool running_ = false, requested_ = false, activeRequest_ = false;
  Activation activation_ = Activation::Automatic;
  std::shared_ptr<std::atomic_bool> cancel_;
  void start();
};
