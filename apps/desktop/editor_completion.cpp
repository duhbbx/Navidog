#include "quesail/database_sql.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include <QRegularExpression>
#include "editor_completion.hpp"
#include <QRunnable>
#include <QSemaphore>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <chrono>
#include <algorithm>
#include <unordered_map>
namespace {
namespace sc = quesail::sql::compiler;
QSemaphore completionSlots(4);
QThreadPool &pool() {
  static QThreadPool p;
  static bool init = [] {
    p.setMaxThreadCount(2);
    p.setStackSize(quesail::sql::compiler::workerStackBytes);
    p.setExpiryTimeout(10000);
    return true;
  }();
  Q_UNUSED(init);
  return p;
}
class CompletionTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  QString text, database, schema;
  QVector<QByteArray> redisKeys;
  int cursor = 0;
  quesail::DatabaseKind kind;
  bool calciteExtensions = false;
  quesail::sql::compiler::ServerVersionOptions versions;
  quesail::MetadataSnapshotPtr metadata;
  QVector<quesail::MetadataSnapshotPtr> related;
  SqlCompletionController::Activation activation = SqlCompletionController::Activation::Automatic;
  std::shared_ptr<std::atomic_bool> cancel;
  void run() override;
signals:
  void completed(const EditorCompletionResult &);
};

void CompletionTask::run() {
  EditorCompletionResult result;
  result.explicitRequest = activation == SqlCompletionController::Activation::Manual;
  if (cancel->load()) {
    emit completed(result);
    completionSlots.release();
    return;
  }
  if (quesail::isMongoFamily(kind)) {
    const auto source = text.left(cursor);
    static const QRegularExpression key(QStringLiteral("([{,])\\s*(\"?)([a-zA-Z0-9_$]*)$"));
    static const QRegularExpression first(QStringLiteral("^\\s*\\{\\s*\"([a-zA-Z]+)\"\\s*:"));
    const auto match = key.match(source);
    if (match.hasMatch()) {
      int depth = 0;
      bool inString = false, escaped = false;
      for (int i = 0; i < match.capturedStart(1); ++i) {
        const auto c = source.at(i);
        if (inString) {
          if (escaped) escaped = false;
          else if (c == '\\') escaped = true;
          else if (c == '"') inString = false;
        } else if (c == '"') inString = true;
        else if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') --depth;
      }
      const bool initial = depth == 0 && match.captured(1) == "{";
      if (!inString && (initial || (depth == 1 && match.captured(1) == ","))) {
        auto candidates = initial ? quesail::mongoCommandNames()
            : quesail::mongoCommandOptions(first.match(source).captured(1));
        const auto prefix = match.captured(3);
        auto end = cursor;
        while (end < text.size() && (text.at(end).isLetterOrNumber() || text.at(end) == '_')) ++end;
        const bool closingQuote = end < text.size() && text.at(end) == '"';
        for (const auto& name : candidates) {
          if (!name.startsWith(prefix, Qt::CaseInsensitive)) continue;
          EditorCompletionItem item;
          item.label = name;
          item.insertText = (match.captured(2).isEmpty() ? QString("\"") : QString{}) +
              name + (closingQuote ? QString{} : QString("\""));
          if (!closingQuote && !text.mid(end).trimmed().startsWith(':')) item.insertText += ": ";
          item.begin = match.capturedStart(3);
          item.end = end;
          item.cursor = item.insertText.size();
          item.kind = "keyword";
          result.items << item;
        }
      }
    }
    result.status = "MongoDB 命令与参数补全";
    emit completed(result);
    completionSlots.release();
    return;
  }
  if (quesail::isRedisFamily(kind)) {
    const auto begin = text.left(cursor).lastIndexOf('\n') + 1;
    const auto prefix = text.mid(begin, cursor - begin);
    const auto word = prefix.trimmed();
    if ((!word.isEmpty() || result.explicitRequest) && !word.startsWith('#') &&
        !word.contains(' ') && !word.contains('\t') && !prefix.endsWith(' ')) {
      auto end = cursor;
      while (end < text.size() && !text.at(end).isSpace()) ++end;
      for (const auto& name : quesail::redisCommandNames()) {
        if (!name.startsWith(word, Qt::CaseInsensitive)) continue;
        EditorCompletionItem item;
        item.label = name;
        item.insertText = name + ' ';
        item.begin = word.isEmpty() ? cursor : cursor - int(word.size());
        item.end = end;
        item.cursor = int(item.insertText.size());
        item.kind = "keyword";
        result.items << item;
      }
    }
    static const QHash<QString, QString> signatures{
        {"GET", "GET key"}, {"SET", "SET key value [EX seconds | PX milliseconds | KEEPTTL] [NX | XX]"},
        {"HGET", "HGET key field"}, {"HSET", "HSET key field value [field value …]"},
        {"HSCAN", "HSCAN key cursor [MATCH pattern] [COUNT count]"},
        {"SCAN", "SCAN cursor [MATCH pattern] [COUNT count] [TYPE type]"},
        {"LRANGE", "LRANGE key start stop"}, {"LLEN", "LLEN key"}, {"SMEMBERS", "SMEMBERS key"},
        {"SSCAN", "SSCAN key cursor [MATCH pattern] [COUNT count]"},
        {"ZRANGE", "ZRANGE key start stop [BYSCORE | BYLEX] [REV] [WITHSCORES]"},
        {"ZADD", "ZADD key score member [score member …]"}, {"XRANGE", "XRANGE key start end [COUNT count]"},
        {"TYPE", "TYPE key"}, {"TTL", "TTL key"}, {"PTTL", "PTTL key"}, {"SELECT", "SELECT index"},
        {"PUBLISH", "PUBLISH channel message"}, {"SLOWLOG", "SLOWLOG GET [count]"}, {"INFO", "INFO [section ...]"},
        {"DEL", "DEL key [key …]"}, {"UNLINK", "UNLINK key [key …]"}, {"EXPIRE", "EXPIRE key seconds"}
    };
    static const QRegularExpression commandAndArguments(QStringLiteral(R"(^\s*([A-Za-z]+)\s+(.*)$)"));
    const auto match = commandAndArguments.match(prefix);
    if (match.hasMatch()) {
      const auto signature = signatures.value(match.captured(1).toUpper());
      result.status = signature;
      const auto argument = match.captured(2);
      if (signature.contains(" key") && !argument.contains(QLatin1Char('"')) &&
          !argument.contains(QLatin1Char(0x27)) && !argument.contains(QLatin1Char(0x5c)) &&
          std::none_of(argument.cbegin(), argument.cend(), [](QChar character) { return character.isSpace(); })) {
        auto end = cursor;
        while (end < text.size() && !text.at(end).isSpace()) ++end;
        for (const auto &key : redisKeys) {
          if (!key.startsWith(argument.toUtf8()) || result.items.size() >= 50) continue;
          const auto quoted = quesail::quoteRedisArgument(key);
          EditorCompletionItem item;
          item.label = quoted;
          item.insertText = quoted + ' ';
          item.begin = cursor - int(argument.size());
          item.end = end;
          item.cursor = int(item.insertText.size());
          item.kind = "variable";
          result.items << item;
        }
      }
    }
    if (result.status.isEmpty())
      result.status = "Redis 命令补全";
    emit completed(result);
    completionSlots.release();
    return;
  }
  try {
    const auto known = quesail::compilerProfileFor(kind, versions);
    if (!known && kind == quesail::DatabaseKind::Kyuubi) {
      result.status = "Kyuubi 的 SQL 引擎未知";
      emit completed(result);
      completionSlots.release();
      return;
    }
    const auto profile = known.value_or(sc::DialectProfile{sc::Dialect::SQLite});
    const auto dialect = profile.dialect;
    sc::CompletionOptions options;
    options.language.calciteExtensions=calciteExtensions;
    options.language.extension=profile.extension;
    if (kind == quesail::DatabaseKind::SQLite) quesail::configureSqliteCompiler(options.language);
    options.language.setServerVersions(versions);
    options.language.limits.sourceBytes = 256 * 1024;
    options.language.limits.tokens = 20000;
    options.maxItems = 128;
    options.columnListOnly = activation == SqlCompletionController::Activation::ColumnList;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    options.language.shouldStop = [flag = cancel, deadline] {
      return flag->load() || std::chrono::steady_clock::now() > deadline;
    };
    const auto bytes = text.toUtf8();
    if (bytes.size() > options.language.limits.sourceBytes) {
      emit completed(result);
      completionSlots.release();
      return;
    }
    const auto byteCursor = text.left(cursor).toUtf8().size();
    const bool hasMetadata = metadata || !related.isEmpty();
    quesail::MetadataCatalog catalog(metadata, related);
    sc::NameResolutionContext context{database.toStdString(),
                                      schema.toStdString(), dialect};
    auto completed =
        sc::completeSql(dialect, bytes.toStdString(), std::size_t(byteCursor),
                        hasMetadata ? &catalog : nullptr, context, options);
    std::unordered_map<std::size_t,int> positions{{0,0}};
    const auto documentPosition=[&](std::size_t offset) {
      auto [entry,inserted]=positions.try_emplace(offset);
      if (inserted)
        entry->second=int(QString::fromUtf8(bytes.constData(),qsizetype(offset)).size());
      return entry->second;
    };
    for (const auto &item : completed.items) {
      if (item.replacement.end > std::size_t(bytes.size()) ||
          item.replacement.begin > item.replacement.end ||
          item.cursor > item.insertText.size() ||
          item.selection > item.insertText.size() - item.cursor)
        continue;
      EditorCompletionItem out;
      out.label = QString::fromStdString(item.label);
      out.insertText = QString::fromStdString(item.insertText);
      out.detail = QString::fromStdString(item.detail);
      out.comment = QString::fromStdString(item.comment).trimmed();
      out.kind = QString::fromLatin1(sc::completionKindName(item.kind));
      out.begin=documentPosition(item.replacement.begin);
      out.end=documentPosition(item.replacement.end);
      out.cursor =
          QString::fromUtf8(item.insertText.data(), int(item.cursor)).size();
      out.selection = QString::fromUtf8(item.insertText.data() + item.cursor,
                                        int(item.selection))
                          .size();
      result.items.push_back(std::move(out));
    }
    if (!completed.suppressed && activation != SqlCompletionController::Activation::ColumnList) {
      using K = quesail::DatabaseKind;
      QStringList additions;
      switch (kind) {
      case K::DuckDb: additions = QStringList{"QUALIFY","read_parquet","read_csv","arg_max","list","count_if"}; break;
      case K::ClickHouse: additions = QStringList{"PREWHERE","QUALIFY","arrayJoin","uniqExact","toStartOfDay","countIf"}; break;
      case K::Doris: case K::StarRocks: additions = QStringList{"BITMAP_UNION","DATE_TRUNC","APPROX_COUNT_DISTINCT"}; break;
      case K::OpenGauss: additions = QStringList{"LISTAGG","GROUPING","NVL"}; break;
      case K::CockroachDb: additions = QStringList{"crdb_internal"}; break;
      case K::YugabyteDb: additions = QStringList{"yb_servers","yb_table_properties"}; break;
      default: break;
      }
      int begin = cursor, end = cursor;
      while (begin > 0 && (text.at(begin-1).isLetterOrNumber() || text.at(begin-1) == '_')) --begin;
      while (end < text.size() && (text.at(end).isLetterOrNumber() || text.at(end) == '_')) ++end;
      const auto prefix = text.mid(begin, cursor - begin);
      if (!prefix.isEmpty()) for (const auto& word : additions) {
        if (!word.startsWith(prefix, Qt::CaseInsensitive)) continue;
        const bool exists = std::any_of(result.items.cbegin(),result.items.cend(),[&](const auto& option) {
            return option.label.compare(word,Qt::CaseInsensitive) == 0;
        });
        if (exists) continue;
        EditorCompletionItem item;
        item.label = item.insertText = word;
        item.detail = quesail::databaseKindName(kind);
        item.begin = begin;
        item.end = end;
        item.cursor = word.size();
        item.kind = "keyword";
        result.items << item;
      }
    }
    if (!completed.diagnostics.empty())
      result.status =
          QString::fromStdString(completed.diagnostics.front().message);
    else if (completed.suppressed)
      result.status = "字符串或注释内不补全";
    else if (hasMetadata && !completed.metadataFresh)
      result.status = "目录候选来自本地缓存，尚未验证";
    else
      result.status =
          completed.parsedScope ? "语法与作用域补全" : "局部语法补全";
    if(metadata && !metadata->objectWarning.isEmpty())result.status+=" · "+metadata->objectWarning;
  } catch (const std::exception &e) {
    result.status = QString::fromUtf8(e.what());
  }
  emit completed(result);
  completionSlots.release();
}
} // namespace
SqlCompletionController::SqlCompletionController(Read read, QObject *parent)
    : QObject(parent), read_(std::move(read)) {
  static const int registered = qRegisterMetaType<EditorCompletionResult>();
  Q_UNUSED(registered);
  timer_.setSingleShot(true);
  timer_.setInterval(70);
  connect(&timer_, &QTimer::timeout, this, &SqlCompletionController::start);
}
SqlCompletionController::~SqlCompletionController() {
  if (cancel_)
    cancel_->store(true);
}
void SqlCompletionController::setContext(quesail::DatabaseKind kind,
                                         const QString &database,
                                         const QString &schema,
                                         bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions) {
  const bool sameScope=kind_==kind && database_==database && schema_==schema &&
                       serverVersions_.iotdbTable == versions.iotdbTable &&
                       serverVersions_.queryEngine == versions.queryEngine;
  if (sameScope && calciteExtensions_ == calciteExtensions && serverVersions_ == versions)
    return;
  kind_ = kind;
  database_ = database;
  schema_ = schema;
  calciteExtensions_=calciteExtensions;
  serverVersions_ = versions;
  if (!sameScope) {
    metadata_.reset();
    related_.clear();
    redisKeys_.clear();
  }
  invalidate();
}
void SqlCompletionController::setMetadataSnapshot(
    quesail::MetadataSnapshotPtr metadata, QVector<quesail::MetadataSnapshotPtr> related) {
  if (metadata &&
      (metadata->driver != kind_ || metadata->database != database_))
    metadata.reset();
  related.erase(std::remove_if(related.begin(), related.end(), [&](const auto &candidate) {
    return !candidate || candidate->driver != kind_ || candidate->database == database_ ||
        candidate->invalidated || (metadata && (candidate->profileId != metadata->profileId ||
                                               candidate->identity != metadata->identity));
  }), related.end());
  if (metadata_ == metadata && related_ == related)
    return;
  // Refresh the active request against the new snapshot without requiring
  // another keystroke. A request already invalidated by focus or an edit
  // is not reopened by a background cache update.
  const bool refresh = activeRequest_;
  const auto activation = activation_;
  metadata_ = std::move(metadata);
  related_ = std::move(related);
  invalidate();
  if (refresh)
    request(activation);
}
void SqlCompletionController::invalidate() {
  ++generation_;
  timer_.stop();
  requested_ = false;
  activeRequest_ = false;
  if (cancel_)
    cancel_->store(true);
  emit cleared();
}
void SqlCompletionController::request(Activation activation) {
  requested_ = true;
  activeRequest_ = true;
  activation_ = activation;
  if (!running_)
    timer_.start(activation == Activation::Manual ? 0 : 70);
}
void SqlCompletionController::start() {
  if (!requested_ || running_)
    return;
  if (!completionSlots.tryAcquire()) {
    timer_.start(80);
    return;
  }
  auto snapshot = read_();
  if (snapshot.first.size() > 256 * 1024 || snapshot.second > snapshot.first.size()) {
    completionSlots.release();
    requested_ = false;
    emit cleared();
    return;
  }
  if (quesail::isMySqlFamily(kind_)) {
    static const QRegularExpression reference(QStringLiteral("\\{\\{\\s*snippet\\s*:\\s*([^{}\\n]*)$"));
    const auto match = reference.match(snapshot.first.left(snapshot.second));
    if (match.hasMatch()) {
      EditorCompletionResult result;
      result.status = "查询片段补全";
      result.explicitRequest = activation_ == Activation::Manual;
      const auto bytes = snapshot.first.toUtf8();
      const auto offset = snapshot.first.left(match.capturedStart()).toUtf8().size();
      const auto tokens = quesail::sql::lex(std::string_view(bytes.constData(),bytes.size()),quesail::sql::Dialect::MySQL).tokens;
      for (const auto &token : tokens) if (token.begin <= std::size_t(offset) && token.end > std::size_t(offset) &&
          (token.kind == quesail::sql::TokenKind::String || token.kind == quesail::sql::TokenKind::Identifier || token.kind == quesail::sql::TokenKind::Comment)) {
        completionSlots.release(); requested_ = false; emit ready(result); return;
      }
      const auto prefix = match.captured(1);
      auto end = snapshot.second;
      while (end < snapshot.first.size() && snapshot.first.at(end) != '}' && snapshot.first.at(end) != '\n') ++end;
      if (snapshot.first.mid(end,2) == "}}") end += 2;
      for (const auto &s : snippets_) {
        if (!s.first.startsWith(prefix,Qt::CaseInsensitive)) continue;
        EditorCompletionItem item;
        item.label = s.first; item.insertText = "{{snippet: " + s.first + "}}"; item.kind = "snippet";
        item.detail = s.second; item.begin = match.capturedStart(); item.end = end; item.cursor = item.insertText.size();
        result.items << item;
        if (result.items.size() >= 128) break;
      }
      completionSlots.release(); requested_ = false; emit ready(result); return;
    }
  }
  auto *task = new CompletionTask;
  task->text = std::move(snapshot.first);
  task->cursor = snapshot.second;
  task->kind = kind_;
  task->calciteExtensions=calciteExtensions_;
  task->versions = quesail::compilerVersionsWithMetadata(serverVersions_, kind_, database_, metadata_);
  task->database = database_;
  task->schema = schema_;
  task->metadata = metadata_;
  task->related = related_;
  task->redisKeys = redisKeys_;
  task->activation = activation_;
  task->cancel = std::make_shared<std::atomic_bool>(false);
  cancel_ = task->cancel;
  running_ = true;
  requested_ = false;
  const auto stamp = generation_;
  connect(
      task, &CompletionTask::completed, this,
      [this, stamp](const EditorCompletionResult &result) {
        running_ = false;
        cancel_.reset();
        if (stamp == generation_)
          emit ready(result);
        if (requested_)
          timer_.start(0);
      },
      Qt::QueuedConnection);
  pool().start(task);
}
#include "editor_completion.moc"
