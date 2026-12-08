#include "metadata_controller.hpp"
#include <QFileInfo>
#include "quesail/query_service.hpp"
#include "query_pane.hpp"
#include "query_snippet_controller.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"
#include <QTabWidget>
#include <QUuid>
#include <algorithm>

namespace {
bool supportsRelatedDatabaseMetadata(quesail::DatabaseKind kind) {
  using quesail::DatabaseKind;
  return quesail::isMySqlFamily(kind) || kind == DatabaseKind::SQLServer ||
         kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s;
}

qint64 snapshotBytes(const quesail::MetadataSnapshot &s) {
  qint64 bytes = sizeof(s);
  for (const auto &o : s.objects) {
    bytes += sizeof(o) + 2 * (o.key.size() + o.kind.size() + o.database.size() +
                              o.schema.size() + o.name.size() + o.type.size() +
                              o.definition.size());
    for (const auto &c : o.columns)
      bytes += sizeof(c) + 2 * (c.name.size() + c.type.size() + c.mode.size());
    for (const auto &c : o.resultColumns)
      bytes += sizeof(c) + 2 * (c.name.size() + c.type.size());
  }
  if (s.statistics)
    for (const auto &t : s.statistics->tables) {
      bytes += sizeof(t) + 2 * (t.name.size() + t.schema.size() +
                                t.database.size() + t.provenance.size());
      for (const auto &col : t.columns)
        bytes += sizeof(col) + 2 * col.name.size();
      for (const auto &index : t.indexes) {
        bytes += sizeof(index) + 2 * index.name.size();
        for (const auto &col : index.columns)
          bytes += sizeof(col) + 2 * col.size();
      }
    }
  return bytes;
}
} // namespace

MetadataController::MetadataController(
    quesail::QueryService &service, QTabWidget &tabs,
    const QVector<quesail::ConnectionProfile> &profiles,
    const QString &cachePath, bool autoRefresh)
    : service_(service), tabs_(tabs), profiles_(profiles), autoRefresh_(autoRefresh) {
  service_.setMetadataCachePath(cachePath);

  refreshDelay_.setSingleShot(true);
  refreshDelay_.setInterval(100);
  connect(&refreshDelay_, &QTimer::timeout, this, &MetadataController::refreshCurrent);
  refreshTimer_.setInterval(15000);
  connect(&refreshTimer_, &QTimer::timeout, this, &MetadataController::refreshCurrent);
  refreshTimer_.start();

  connect(&tabs_, &QTabWidget::currentChanged, this, &MetadataController::scheduleRefresh);
  connect(&service_, &quesail::QueryService::connectionStatesChanged,
          this, &MetadataController::scheduleRefresh);
  connect(&service_, &quesail::QueryService::metadataInvalidated,
          this, &MetadataController::invalidate);
  connect(&service_, &quesail::QueryService::metadataCompleted,
          this, &MetadataController::complete);
  connect(&service_, &quesail::QueryService::completed, this, [this] {
    // The window updates each query's session and transaction state on completion.
    QTimer::singleShot(0, this, [this] {
      for (int i = 0; i < tabs_.count(); ++i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i)))
          updateContext(*pane);
      refreshCurrent();
    });
  });
  connect(&service_, &quesail::QueryService::catalogCompleted, this, [this] {
    QTimer::singleShot(0, this, &MetadataController::refreshCurrent);
  });
  connect(&service_, &quesail::QueryService::tableDesignCompleted,
          this, &MetadataController::scheduleRefresh);
}

void MetadataController::setAutoRefreshEnabled(bool enabled) {
  autoRefresh_ = enabled;
  scheduleRefresh();
}

MetadataController::Context MetadataController::contextFor(const WorkspacePane &pane) const {
  Context context;
  auto database = pane.database;
  if (auto *query = dynamic_cast<const QueryPane *>(&pane);
      query && query->kind == quesail::WorkspaceTabKind::Query) {
    context.editor = query->editor;
    context.schema = query->schema;
    context.sessionLocal = query->sessionContextChanged;
  } else if (auto *source = dynamic_cast<const SourcePane *>(&pane)) {
    context.editor = source->editor;
    context.schema = source->node.schema;
  } else if (auto *table = dynamic_cast<const TablePane *>(&pane); table && table->triggerSql) {
    context.editor = table->triggerSql;
    context.schema = table->tableNode().schema;
  } else if (auto *snippet = dynamic_cast<const QuerySnippetPane *>(&pane)) {
    context.editor = snippet->sqlEditor();
  } else {
    const auto editor = pane.metadataEditor();
    if (!editor.editor)
      return context;
    context.editor = editor.editor;
    context.schema = editor.schema;
    context.sessionLocal = editor.sessionLocal;
    if (!editor.database.isEmpty()) database = editor.database;
  }

  const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &p) { return p.id == pane.profileId; });
  if (profile != profiles_.cend() && !quesail::isCommandDatabase(profile->driver)) {
    context.profile = &*profile;
    context.database = quesail::metadataDatabase(*profile, database);
    context.key = quesail::metadataKey(*profile, context.database, context.schema);
  }
  return context;
}

quesail::MetadataSnapshotPtr MetadataController::snapshot(
    const quesail::ConnectionProfile &profile, const QString &database,
    const QString &schema) const {
  return snapshot(quesail::metadataKey(profile, quesail::metadataDatabase(profile, database), schema));
}

quesail::MetadataSnapshotPtr MetadataController::assistantSnapshot(
    const quesail::ConnectionProfile &profile, const QString &database, const QString &schema) const {
  auto specific = snapshot(profile, database, schema);
  if (schema.isEmpty() || (specific && specific->usable()))
    return specific;
  const auto all = snapshot(profile, database, {});
  if (all && !all->invalidated && (!specific || specific->invalidated || all->refreshedMs > specific->refreshedMs))
    return all;
  return specific;
}

bool MetadataController::requestAssistantObjects(const quesail::ConnectionProfile &profile,
                                                  const QString &database, const QString &schema) {
  Context context;
  context.profile = &profile;
  context.database = quesail::metadataDatabase(profile, database);
  context.schema = schema;
  context.key = quesail::metadataKey(profile, context.database, schema);
  if (transactionOpen(profile.id, context.database))
    return false;
  if (std::any_of(requests_.cbegin(), requests_.cend(), [&](const auto &pending) { return pending.key == context.key; }))
    return true;
  const auto entry = cache_.constFind(context.key);
  if (entry == cache_.cend())
    return request(context, false);
  if (entry->retryAt > QDateTime::currentMSecsSinceEpoch() || (entry->snapshot && entry->snapshot->usable()))
    return false;
  const bool localFile = quesail::isFileDatabase(profile.driver) && QFileInfo(context.database).isFile();
  return (localFile || service_.isConnected(profile.id)) && request(context, true);
}

quesail::MetadataSnapshotPtr MetadataController::snapshot(const QString &key) const {
  const auto entry = cache_.constFind(key);
  return entry == cache_.cend() ? quesail::MetadataSnapshotPtr{} : entry->snapshot;
}

void MetadataController::removeProfile(const QString &id) {
  for (auto it = cache_.begin(); it != cache_.end();) {
    if (it->profileId == id) {
      snapshotOrder_.removeAll(it.key());
      it = cache_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = requests_.begin(); it != requests_.end();) {
    if (it->profileId == id)
      it = requests_.erase(it);
    else
      ++it;
  }
  for (int i = 0; i < tabs_.count(); ++i) {
    auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i));
    if (!pane || pane->profileId != id)
      continue;
    if (auto *editor = contextFor(*pane).editor) {
      pane->setProperty("metadataKey", {});
      editor->setMetadataSnapshot({});
      editor->setMetadataSyncState({});
    }
  }
  service_.removeMetadata(id);
}

WorkspacePane *MetadataController::currentPane() const {
  return dynamic_cast<WorkspacePane *>(tabs_.currentWidget());
}

bool MetadataController::transactionOpen(const QString &id, const QString &database) const {
  for (int i = 0; i < tabs_.count(); ++i)
    if (auto *pane = dynamic_cast<QueryPane *>(tabs_.widget(i));
        pane && pane->profileId == id &&
        (pane->database == database || pane->sessionDatabase == database) &&
        (pane->executing ||
         pane->transactionState == quesail::TransactionState::Active ||
         pane->transactionState == quesail::TransactionState::Failed))
      return true;
  return false;
}

void MetadataController::updateContext(WorkspacePane &pane) {
  const auto context = contextFor(pane);
  if (!context.editor || pane.property("closingWorkspace").toBool())
    return;
  if (dynamic_cast<QueryPane *>(&pane) || dynamic_cast<QuerySnippetPane *>(&pane) ||
      pane.metadataEditor().editor)
    connect(context.editor, &QPlainTextEdit::textChanged, this,
            &MetadataController::editorChanged, Qt::UniqueConnection);
  if (pane.property("metadataKey").toString() != context.key)
    context.editor->setMetadataSyncState({});
  pane.setProperty("metadataKey", context.key);
  updateEditorSnapshots(context);
  if (context.profile && !cache_.contains(context.key))
    request(context, false);
}

void MetadataController::updateEditorSnapshots(const Context &context) {
  if (!context.profile || context.sessionLocal ||
      transactionOpen(context.profile->id, context.database)) {
    context.editor->setMetadataSnapshot({});
    return;
  }
  context.editor->setMetadataSnapshot(snapshot(context.key), relatedSnapshots(context));
}

QVector<quesail::MetadataSnapshotPtr> MetadataController::relatedSnapshots(const Context &context) const {
  QVector<quesail::MetadataSnapshotPtr> related;
  const auto &profile = *context.profile;
  if (!supportsRelatedDatabaseMetadata(profile.driver))
    return related;
  const auto identity = quesail::metadataIdentity(profile);
  for (auto entry = snapshotOrder_.crbegin(); entry != snapshotOrder_.crend(); ++entry) {
    const auto candidate = snapshot(*entry);
    if (!candidate || candidate->profileId != profile.id || candidate->identity != identity ||
        candidate->invalidated || candidate->database == context.database ||
        transactionOpen(profile.id, candidate->database))
      continue;
    const auto previous = std::find_if(related.begin(), related.end(), [&](const auto &known) {
      return known->database == candidate->database;
    });
    if (previous == related.end()) related.push_back(candidate);
    else if (!(*previous)->usable() && candidate->usable()) *previous = candidate;
  }
  return related;
}

bool MetadataController::request(const Context &context, bool refresh) {
  for (const auto &pending : requests_)
    if (pending.key == context.key)
      return false;
  const auto id = QUuid::createUuid().toString();
  if (!service_.metadata(*context.profile, context.database, context.schema, id, refresh))
    return false;
  requests_.insert(id, {context.key, context.profile->id, context.database, refresh});
  return true;
}

void MetadataController::complete(const QString &requestId, const quesail::MetadataResult &result) {
  const auto it = requests_.find(requestId);
  if (it == requests_.end())
    return;
  const auto request = it.value();
  requests_.erase(it);

  auto &entry = cache_[request.key];
  entry.profileId = request.profileId;
  if (result.superseded) {
    // The table structure changed past this worker's cache epoch. The
    // refresh was preempted, so reconnect backoff would delay completion.
    entry.failures = 0;
    entry.retryAt = 0;
    scheduleRefresh();
    return;
  }
  if (result.snapshot) {
    entry.snapshot = result.snapshot;
    snapshotOrder_.removeAll(request.key);
    snapshotOrder_ << request.key;
  }
  if (!request.refresh) {
    scheduleRefresh();
  } else if (!result.error.isEmpty() || result.cancelled || !result.snapshot) {
    entry.failures = std::min(5, entry.failures + 1);
    entry.retryAt = QDateTime::currentMSecsSinceEpoch() +
                    std::min(300, 15 * (1 << entry.failures)) * 1000LL;
  } else {
    entry.failures = 0;
    entry.retryAt = 0;
  }

  if (result.snapshot)
    evictSnapshots();
  publish(request.key, request.profileId, request.refresh ? &result : nullptr);
}

void MetadataController::invalidate(const QString &id, const QString &database) {
  for (auto it = cache_.begin(); it != cache_.end(); ++it) {
    const auto &snapshot = it->snapshot;
    if (!snapshot || snapshot->profileId != id || snapshot->invalidated ||
        (!database.isEmpty() && snapshot->database != database))
      continue;
    auto invalidated = std::make_shared<quesail::MetadataSnapshot>(*snapshot);
    invalidated->invalidated = true;
    it->snapshot = std::move(invalidated);
    publish(it.key(), id);
  }
  scheduleRefresh();
}

void MetadataController::evictSnapshots() {
  qint64 bytes = 0;
  for (const auto &key : snapshotOrder_)
    bytes += snapshotBytes(*snapshot(key));
  while (snapshotOrder_.size() > 4 || bytes > 32 * 1024 * 1024) {
    const auto key = snapshotOrder_.takeFirst();
    const auto entry = cache_.take(key);
    bytes -= snapshotBytes(*entry.snapshot);
    publish(key, entry.profileId);
  }
}

void MetadataController::publish(const QString &key, const QString &profileId,
                                 const quesail::MetadataResult *refreshResult) {
  for (int i = 0; i < tabs_.count(); ++i) {
    auto *pane = dynamic_cast<WorkspacePane *>(tabs_.widget(i));
    if (!pane || pane->profileId != profileId || pane->property("closingWorkspace").toBool())
      continue;
    const auto context = contextFor(*pane);
    if (!context.editor || !context.profile)
      continue;
    const bool primary = context.key == key;
    if (!primary && !supportsRelatedDatabaseMetadata(context.profile->driver))
      continue;
    if (primary && refreshResult) {
      context.editor->setProperty("metadataSyncError", refreshResult->error);
      context.editor->setMetadataSyncState(refreshResult->error.isEmpty()
                                               ? QString{}
                                               : "后台校验失败，将自动重试");
    }
    updateEditorSnapshots(context);
  }
}

void MetadataController::editorChanged() {
  const auto *pane = currentPane();
  if (pane && contextFor(*pane).editor == sender())
    scheduleRefresh();
}

void MetadataController::scheduleRefresh() {
  if (autoRefresh_ && !refreshDelay_.isActive())
    refreshDelay_.start();
}

void MetadataController::refreshCurrent() {
  auto *pane = currentPane();
  if (!autoRefresh_ || !pane || pane->property("closingWorkspace").toBool())
    return;
  const auto context = contextFor(*pane);
  if (!context.editor || !context.profile)
    return;
  if (pane->property("metadataKey").toString() != context.key) {
    updateContext(*pane);
    return;
  }
  if (context.sessionLocal || transactionOpen(context.profile->id, context.database)) {
    context.editor->setMetadataSnapshot({});
    return;
  }
  const auto entry = cache_.constFind(context.key);
  if (entry != cache_.cend()) {
    if (entry->retryAt > QDateTime::currentMSecsSinceEpoch())
      return;
    if (entry->snapshot && entry->snapshot->usable()) {
      updateEditorSnapshots(context);
      context.editor->setMetadataSyncState({});
      return;
    }
  }
  if (!service_.isConnected(context.profile->id)) {
    context.editor->setMetadataSyncState("连接后自动校验对象");
    return;
  }
  if (!service_.busy() && request(context, true))
    context.editor->setMetadataSyncState("正在后台校验对象");
}
