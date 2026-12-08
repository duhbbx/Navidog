#include "quesail/database_sql.hpp"
#include "editor.hpp"
#include "components.hpp"
#include "quesail/sql.hpp"
#include "quesail/operation_timing.hpp"
#include <QAbstractItemView>
#include <QFontDatabase>
#include <QHeaderView>
#include <QHelpEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextEdit>
#include <QTextLayout>
#include <QToolTip>
#include <QTreeView>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace {
quesail::sql::Dialect displayDialect(quesail::sql::compiler::Dialect dialect) {
  namespace sc = quesail::sql::compiler;
  using View = quesail::sql::Dialect;
  switch (dialect) {
  case sc::Dialect::MySQL:
  case sc::Dialect::MariaDB:
  case sc::Dialect::TiDB:
  case sc::Dialect::OceanBase: return View::MySQL;
  case sc::Dialect::Oracle:
  case sc::Dialect::Db2: return View::Oracle;
  case sc::Dialect::SQLServer: return View::SQLServer;
  case sc::Dialect::SQLite: return View::SQLite;
  case sc::Dialect::SparkSql: return View::SparkSql;
  case sc::Dialect::GoogleSql: return View::GoogleSql;
  case sc::Dialect::Snowflake: return View::Snowflake;
  case sc::Dialect::Impala: return View::Impala;
  case sc::Dialect::Dremio: return View::Dremio;
  case sc::Dialect::Databend: return View::Databend;
  case sc::Dialect::Kylin: return View::Kylin;
  case sc::Dialect::SapHana: return View::SapHana;
  case sc::Dialect::Phoenix: return View::Phoenix;
  case sc::Dialect::Informix: return View::Informix;
  case sc::Dialect::Vertica: return View::Vertica;
  case sc::Dialect::Teradata: return View::Teradata;
  case sc::Dialect::Exasol: return View::Exasol;
  case sc::Dialect::QuestDb: return View::QuestDb;
  case sc::Dialect::InfluxDb3: return View::InfluxDb3;
  case sc::Dialect::CnosDb: return View::CnosDb;
  case sc::Dialect::Tdengine: return View::Tdengine;
  case sc::Dialect::IoTDbTable: return View::IoTDbTable;
  case sc::Dialect::IoTDbTree: return View::IoTDbTree;
  case sc::Dialect::H2: return View::H2;
  case sc::Dialect::PostgreSQL: return View::PostgreSQL;
  }
  return View::PostgreSQL;
}
quesail::sql::compiler::Dialect displayDialect(quesail::DatabaseKind kind) {
  return quesail::compilerDialectFor(kind).value_or(quesail::sql::compiler::Dialect::PostgreSQL);
}
constexpr auto sqlScopeFont = "quesailSqlScopeFont";
constexpr auto sqlScopeIndent = "quesailSqlScopeIndent";
constexpr auto sqlLocalFont = "quesailSqlLocalFont";
constexpr auto sqlLocalIndent = "quesailSqlLocalIndent";
constexpr auto sqlAppearanceWatch = "quesailSqlAppearanceWatch";

void refreshSqlTextAppearance(QWidget &widget) {
  QFont font = widget.property(sqlLocalFont).value<QFont>();
  int indent = qMax(1, widget.property(sqlLocalIndent).toInt());
  for (auto *owner = &widget; owner; owner = owner->parentWidget()) {
    const auto scopedFont = owner->property(sqlScopeFont);
    if (!scopedFont.isValid())
      continue;
    font = scopedFont.value<QFont>();
    indent = owner->property(sqlScopeIndent).toInt();
    break;
  }
  // Set an explicit local rule so the application's general UI font cannot
  // override a SQL font. Quote the family as a stylesheet string.
  auto name = font.family();
  name.replace('\\', "\\\\").replace('"', "\\\"");
  const auto rule = QString("%1 { font-family: \"%2\"; font-size: %3pt; }")
      .arg(qobject_cast<QPlainTextEdit *>(&widget) ? "QPlainTextEdit" :
           qobject_cast<QTextEdit *>(&widget) ? "QTextEdit" : "QLineEdit",
           name, QString::number(font.pointSize()));
  if (widget.styleSheet() != rule) {
    widget.setFont(font);
    widget.setStyleSheet(rule);
  }
  if (auto *edit = qobject_cast<QPlainTextEdit *>(&widget))
    edit->setTabStopDistance(edit->fontMetrics().horizontalAdvance(' ') * indent);
  else if (auto *richEdit = qobject_cast<QTextEdit *>(&widget))
    richEdit->setTabStopDistance(richEdit->fontMetrics().horizontalAdvance(' ') * indent);
}

class SqlAppearanceWatcher final : public QObject {
public:
  explicit SqlAppearanceWatcher(QWidget &widget) : QObject(&widget) { widget.installEventFilter(this); }
private:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Show || event->type() == QEvent::ParentChange)
      refreshSqlTextAppearance(*static_cast<QWidget *>(object));
    return false;
  }
};

void setSqlTextStyle(QPlainTextEdit *view) {
  installSqlTextAppearance(*view);
  view->setLineWrapMode(QPlainTextEdit::NoWrap);
}
} // namespace

QFont sqlTextFont(const QString &family, int size) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  const auto families = QFontDatabase::families();
#else
  const auto families = QFontDatabase().families();
#endif
  auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  for (const auto &candidate : {family, QString("Menlo"), QString("Consolas")})
    if (!candidate.isEmpty() && families.contains(candidate, Qt::CaseInsensitive)) {
      font.setFamily(candidate);
      break;
    }
  font.setStyleHint(QFont::Monospace);
  font.setPointSize(qBound(8, size, 24));
  return font;
}

void installSqlTextAppearance(QWidget &widget) {
  if (widget.property(sqlAppearanceWatch).toBool())
    return;
  widget.setProperty(sqlAppearanceWatch, true);
  widget.setProperty("sqlTextViewport", true);
  static const auto defaultFont = sqlTextFont();
  widget.setProperty(sqlLocalFont, defaultFont);
  widget.setProperty(sqlLocalIndent, 4);
  if (auto *edit = qobject_cast<QPlainTextEdit *>(&widget))
    edit->document()->setDocumentMargin(0);
  else if (auto *richEdit = qobject_cast<QTextEdit *>(&widget))
    richEdit->document()->setDocumentMargin(0);
  new SqlAppearanceWatcher(widget);
  refreshSqlTextAppearance(widget);
}

void setSqlTextAppearance(QWidget &owner, const QString &family, int size, int indent) {
  owner.setProperty(sqlScopeFont, sqlTextFont(family, size));
  owner.setProperty(sqlScopeIndent, qBound(1, indent, 8));
  refreshSqlTextAppearances(owner);
}

void refreshSqlTextAppearances(QWidget &owner) {
  if (owner.property(sqlAppearanceWatch).toBool())
    refreshSqlTextAppearance(owner);
  for (auto *widget : owner.findChildren<QWidget *>())
    if (widget->property(sqlAppearanceWatch).toBool())
      refreshSqlTextAppearance(*widget);
}

namespace {
template <typename Apply>
bool highlightSqlBlock(const QString &text, quesail::sql::Dialect dialect,
                       bool inComment, Apply apply) {
    int start = 0;
    if (inComment) {
      auto end = text.indexOf("*/");
      if (end < 0) {
        apply(0, text.size(), QColor("#8997a3"));
        return true;
      }
      start = end + 2;
      apply(0, start, QColor("#8997a3"));
    }
    const auto bytes = text.mid(start).toUtf8();
    const auto tokens =
        quesail::sql::lex(std::string_view(bytes.constData(), bytes.size()),
                         dialect);
    static const std::unordered_set<std::string> words = {
        "SELECT", "FROM",   "WHERE",   "JOIN",   "ON",    "AS",     "LEFT",
        "RIGHT",  "INNER",  "OUTER",   "GROUP",  "BY",    "HAVING", "ORDER",
        "DESC",   "ASC",    "LIMIT",   "OFFSET", "AND",   "OR",     "NOT",
        "NULL",   "IS",     "IN",      "WITH",   "UNION", "ALL",    "DISTINCT",
        "INSERT", "INTO",   "VALUES",  "UPDATE", "SET",   "DELETE", "CREATE",
        "TABLE",  "DROP",   "ALTER",   "CASE",   "WHEN",  "THEN",   "ELSE",
        "END",    "COUNT",  "SUM",     "ROUND",  "AVG",   "MIN",    "MAX",
        "BEGIN",  "COMMIT", "ROLLBACK", "DATABASE", "SCHEMA", "USER",
        "INDEX", "VIEW", "MATERIALIZED", "TRIGGER", "FUNCTION", "PROCEDURE",
        "PACKAGE", "DECLARE", "RETURN", "RETURNS", "LANGUAGE", "EXECUTE",
        "CALL", "IF", "EXISTS", "PRIMARY", "FOREIGN", "KEY", "REFERENCES",
        "DEFAULT", "CHECK", "CONSTRAINT", "UNIQUE", "COLLATE", "OWNER",
        "CHARACTER", "CHARSET", "ENGINE", "TABLESPACE", "ADD", "COLUMN",
        "RENAME", "CASCADE", "RESTRICT", "OVER", "PARTITION", "WINDOW",
        "RETURNING", "OUTPUT", "TOP", "FETCH", "NEXT", "ONLY", "CONFLICT",
        "REPLACE", "GRANT", "REVOKE", "INTEGER", "INT", "BIGINT", "VARCHAR",
        "VARCHAR2", "TEXT", "DECIMAL", "NUMERIC", "BOOLEAN", "TIMESTAMP"};
    std::size_t previousEnd = 0;
    int position = start;
    for (auto token : tokens.tokens) {
      position += QString::fromUtf8(bytes.constData() + previousEnd,
                                    token.begin - previousEnd).size();
      const auto spelling = QString::fromUtf8(bytes.constData() + token.begin,
                                              token.end - token.begin);
      QColor color;
      if (token.kind == quesail::sql::TokenKind::Comment)
        color = QColor("#8997a3");
      else if (token.kind == quesail::sql::TokenKind::String)
        color = QColor("#247867");
      else if (token.kind == quesail::sql::TokenKind::Number)
        color = QColor("#a76932");
      else if (token.kind == quesail::sql::TokenKind::Word) {
        const auto word = spelling.toUpper().toStdString();
        if (words.count(word) || (dialect == quesail::sql::Dialect::MySQL &&
                                  (word == "DIV" || word == "MOD" || word == "FOR" ||
                                   word == "LOCK" || word == "NOWAIT" || word == "LOCKED")))
          color = QColor("#315bb0");
      }
      if (color.isValid())
        apply(position, spelling.size(), color);
      position += spelling.size();
      previousEnd = token.end;
    }
    return std::any_of(tokens.diagnostics.begin(), tokens.diagnostics.end(),
                       [](const auto &diagnostic) {
                         return diagnostic.message.find("注释") != std::string::npos;
                       });
}
}

bool applySqlBlockColors(const QString &text, quesail::DatabaseKind kind, bool inComment,
                         const std::function<void(int, int, const QColor &)> &apply) {
  return highlightSqlBlock(text, displayDialect(displayDialect(kind)), inComment, apply);
}

namespace {
struct SqlLogBlock final : QTextBlockUserData {
  SqlLogBlock(quesail::DatabaseKind kind, int prefixLength, bool first,
              const QColor &color, const std::shared_ptr<const QString> &copyText, bool queryFailure)
      : kind(kind), prefixLength(prefixLength), first(first), color(color), copyText(copyText),
        queryFailure(queryFailure) {}
  quesail::DatabaseKind kind;
  int prefixLength;
  bool first;
  QColor color;
  std::weak_ptr<const QString> copyText;
  bool queryFailure;
};
}

class SqlHighlighter final : public QSyntaxHighlighter {
public:
  explicit SqlHighlighter(QTextDocument *document, bool log = false)
      : QSyntaxHighlighter(document), log_(log) {}
  bool isLog() const { return log_; }
  void setDialect(quesail::sql::compiler::Dialect dialect) {
    const auto next = displayDialect(dialect);
    if (next == dialect_)
      return;
    dialect_ = next;
    if (document())
      rehighlight();
  }

  void setCommandMode(quesail::DatabaseKind kind) {
    if (commandKind_ == kind) return;
    commandKind_ = kind;
    rehighlight();
  }

protected:
  void highlightBlock(const QString &line) override {
    auto kind = commandKind_;
    auto dialect = dialect_;
    int prefix = 0;
    bool continuedComment = previousBlockState() == 1;
    if (log_) {
      const auto *info = dynamic_cast<const SqlLogBlock *>(currentBlockUserData());
      if (!info) {
        setCurrentBlockState(0);
        return;
      }
      if (info->queryFailure) {
        const QColor red("#bd303d");
        const auto heading = QStringLiteral("执行失败：");
        const auto serverPrefix = QStringLiteral("ERROR:");
        const auto text = QStringView(line);
        int marker = info->prefixLength;
        if (info->first && text.mid(marker).startsWith(heading)) {
          setFormat(marker, heading.size(), red);
          marker += heading.size();
        }
        while (marker < text.size() && text.at(marker).isSpace()) ++marker;
        if (text.mid(marker).startsWith(serverPrefix, Qt::CaseInsensitive))
          setFormat(marker, serverPrefix.size(), red);
        setCurrentBlockState(0);
        return;
      }
      if (info->color.isValid()) {
        setFormat(0, line.size(), info->color);
        setCurrentBlockState(0);
        return;
      }
      kind = info->kind;
      dialect = displayDialect(displayDialect(kind));
      prefix = info->prefixLength;
      if (prefix) setFormat(0, prefix, QColor("#536f89"));
      continuedComment &= !info->first;
    }
    const auto text = prefix ? line.mid(prefix) : line;
    if (quesail::isGraphDatabase(kind)) {
      static const QRegularExpression parts(
          R"re((//.*)|('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*"|`(?:[^`]|``)*`)|(\$[\p{L}\p{N}_]+)|(\b(?:MATCH|OPTIONAL|WHERE|RETURN|UNWIND|WITH|CALL|YIELD|CREATE|MERGE|SET|REMOVE|DETACH|DELETE|ORDER\s+BY|LIMIT|SKIP|USE|GO|FETCH|LOOKUP|INSERT|UPSERT|TAG|EDGE|SPACE|DESCRIBE|ASC|DESC|UNION|AS|DISTINCT|SHOW|ON|NOT|AND|OR|IN|IS|NULL|TRUE|FALSE)\b))re",
          QRegularExpression::CaseInsensitiveOption);
      auto matches = parts.globalMatch(text);
      while (matches.hasNext()) {
        const auto part = matches.next();
        const auto color = part.capturedStart(1)>=0 ? "#8997a3" : part.capturedStart(2)>=0 ? "#247867" :
                           part.capturedStart(3)>=0 ? "#9b5823" : "#315bb0";
        setFormat(prefix+part.capturedStart(),part.capturedLength(),QColor(color));
      }
      setCurrentBlockState(0);
      return;
    }
    if (quesail::isMongoFamily(kind)) {
      static const QRegularExpression strings(R"re("(?:[^"\\]|\\.)*")re");
      auto matches = strings.globalMatch(text);
      while (matches.hasNext()) {
        const auto match = matches.next();
        const bool key = text.mid(match.capturedEnd()).trimmed().startsWith(':');
        setFormat(prefix + match.capturedStart(), match.capturedLength(), QColor(key ? "#315bb0" : "#247867"));
      }
      setCurrentBlockState(0);
      return;
    }
    if (quesail::isRedisFamily(kind)) {
      int first = 0;
      while (first < text.size() && text.at(first).isSpace()) ++first;
      int end = first;
      while (end < text.size() && !text.at(end).isSpace()) ++end;
      if (first < end) {
        if (text.at(first) == '#') setFormat(prefix + first, text.size() - first, QColor("#8997a3"));
        else setFormat(prefix + first, end - first, QColor("#315bb0"));
      }
      setCurrentBlockState(0);
      return;
    }
    setCurrentBlockState(highlightSqlBlock(text, dialect, continuedComment,
        [this, prefix](int start, int length, const QColor &color) { setFormat(prefix + start, length, color); }));
  }

private:
  bool log_;
  quesail::sql::Dialect dialect_ = quesail::sql::Dialect::PostgreSQL;
  quesail::DatabaseKind commandKind_ = quesail::DatabaseKind::Unknown;
};
void appendPlainLogText(QTextEdit &view, const QString &text) {
  auto *vertical = view.verticalScrollBar();
  const bool follow = vertical->value() == vertical->maximum();
  QTextCursor cursor(view.document());
  cursor.movePosition(QTextCursor::End);
  cursor.beginEditBlock();
  if (!view.document()->isEmpty()) cursor.insertBlock(QTextBlockFormat{}, QTextCharFormat{});
  cursor.insertText(text);
  cursor.endEditBlock();
  if (follow) vertical->setValue(vertical->maximum());
}

namespace {
template <typename View>
void appendHighlightedLog(View &view, QString text,
                          quesail::DatabaseKind kind, int prefixLength, const QColor &color,
                          const std::shared_ptr<const QString> &copyText, bool queryFailure = false) {
  auto *document = view.document();
  SqlHighlighter *highlighter = nullptr;
  for (auto *child : document->children())
    if (auto *sqlHighlighter = dynamic_cast<SqlHighlighter *>(child);
        sqlHighlighter && sqlHighlighter->isLog()) {
      highlighter = sqlHighlighter;
      break;
    }
  if (!highlighter)
    highlighter = new SqlHighlighter(document, true);
  text.replace("\r\n", "\n").replace('\r', '\n').replace(QChar::ParagraphSeparator, '\n');
  if constexpr (std::is_same_v<View, QTextEdit>)
    appendPlainLogText(view, text);
  else
    view.appendPlainText(text);
  const int firstLine = document->blockCount() - int(text.count('\n') + 1);
  auto block = document->findBlockByNumber(qMax(0, firstLine));
  for (; block.isValid(); block = block.next()) {
    const bool first = block.blockNumber() == firstLine;
    block.setUserData(new SqlLogBlock(kind, first ? prefixLength : 0, first, color, copyText, queryFailure));
    highlighter->rehighlightBlock(block);
  }
}
}

void appendSqlToLog(QPlainTextEdit &view, const QString &sql,
                    quesail::DatabaseKind kind, const QString &prefix,
                    const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, prefix + sql, kind, int(prefix.size()), {}, copyText);
}

void appendQueryFailureToLog(QPlainTextEdit &view, const QString &timestamp, const QString &summary) {
  appendHighlightedLog(view, timestamp + summary, quesail::DatabaseKind::Unknown, int(timestamp.size()), {}, {}, true);
}

void appendColoredLogText(QPlainTextEdit &view, const QString &text, const QColor &color,
                          const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, text, quesail::DatabaseKind::Unknown, 0, color, copyText);
}

void appendSqlToLog(QTextEdit &view, const QString &sql, quesail::DatabaseKind kind,
                    const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, sql, kind, 0, {}, copyText);
}

void appendColoredLogText(QTextEdit &view, const QString &text, const QColor &color,
                          const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, text, quesail::DatabaseKind::Unknown, 0, color, copyText);
}

QString logCopyTextAt(const QTextBlock &block) {
  const auto *info = dynamic_cast<const SqlLogBlock *>(block.userData());
  const auto text = info ? info->copyText.lock() : nullptr;
  return text ? *text : QString{};
}

SqlReadOnlyView::SqlReadOnlyView(QWidget* parent)
    : SqlTextView(parent), highlighter_(new SqlHighlighter(document())) {
  setSqlTextStyle(this);
  setReadOnly(true);
}
void SqlReadOnlyView::setDialect(quesail::sql::compiler::Dialect dialect) {
  setFoldDialect(dialect, displayDialect(dialect), quesail::sql::compiler::SqlExtension::None);
  if (dialect_ == dialect && extension_ == quesail::sql::compiler::SqlExtension::None)
    return;
  extension_ = quesail::sql::compiler::SqlExtension::None;
  dialect_ = dialect;
  ++formatContext_;
  highlighter_->setDialect(dialect);
}
void SqlReadOnlyView::setDatabaseKind(quesail::DatabaseKind kind) {
  const auto extension = quesail::compilerExtensionFor(kind);
  setFoldDialect(displayDialect(kind), displayDialect(displayDialect(kind)), extension,
                 !quesail::isCommandDatabase(kind));
  if (dialect_ == displayDialect(kind) && extension_ == extension) return;
  dialect_ = displayDialect(kind);
  extension_ = extension;
  highlighter_->setDialect(dialect_);
  ++formatContext_;
}
void SqlReadOnlyView::setSourceSql(const QString &sql) {
  if (sourceSql_ == sql)
    return;
  sourceSql_ = sql;
  setPlainText(sourceSql_);
}
SqlEditor::SqlEditor(QWidget *parent, QWidget *completionHost)
    : SqlTextView(parent), highlighter_(new SqlHighlighter(document())),
      completionList_(new QTreeView(completionHost ? completionHost : this)) {
  highlighter_->setParent(this);
  setObjectName("sqlEditor");
  setSqlTextStyle(this);
  connect(this, &QPlainTextEdit::cursorPositionChanged, this,
          &SqlEditor::updateEditorSelections);
  diagnosticCard_ = new quesail::ui::DiagnosticCard(this);
  diagnosticController_ = new SqlDiagnosticController(
      [this] {
        return textSnapshot();
      },
      this);
  connect(diagnosticController_, &SqlDiagnosticController::updated, this,
          [this](const SqlCheckResult &result) {
            localDiagnostics_ = result.diagnostics;
            diagnosticStatus_ = result.status;
            const auto sync = property("metadataSyncState").toString();
            if (!largeDocument_ && !sync.isEmpty())
              diagnosticStatus_ += " · " + sync;
            refreshDiagnostics();
          });
  connect(this, &QPlainTextEdit::textChanged, this, [this] { setLiveSafetyMarks({}); });
  completionController_ = new SqlCompletionController(
      [this] {
        return std::pair<QString, int>{document()->characterCount() > sqlSelectionLimit + 1
                                           ? QString{} : textSnapshot(),
                                       textCursor().position()};
      },
      this);
  connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
    if (!largeDocument_)
      completionController_->invalidate();
  });
  connect(completionController_, &SqlCompletionController::cleared, this, [this] {
    completionRevision_ = -1;
    if (completionList_) completionList_->hide();
  });

  // The list is a child of the editor or its container. It can receive clicks without
  // opening a Qt::Popup, which grabs mouse events for the entire window.
  auto *popup = completionList_.data();
  popup->setObjectName("sqlCompletionPopup");
  popup->setAccessibleName("SQL 补全");
  popup->setFocusPolicy(Qt::NoFocus);
  popup->setRootIsDecorated(false);
  popup->setUniformRowHeights(true);
  popup->setHeaderHidden(true);
  popup->setItemsExpandable(false);
  popup->setSelectionMode(QAbstractItemView::SingleSelection);
  popup->setSelectionBehavior(QAbstractItemView::SelectRows);
  popup->setEditTriggers(QAbstractItemView::NoEditTriggers);
  popup->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  popup->header()->setStretchLastSection(true);
  popup->setStyleSheet("QTreeView#sqlCompletionPopup { background: white; border: 1px solid #a9bfd4; }");
  auto *model = new QStandardItemModel(0, 2, popup);
  popup->setModel(model);
  popup->hide();
  installEventFilter(this);
  connect(
      completionController_, &SqlCompletionController::ready, this,
      [this, popup, model](const EditorCompletionResult &result) {
        if (isReadOnly() || !isVisible() || !hasFocus())
          return;
        setProperty("sqlCompletionStatus", result.status);
        if (result.items.isEmpty()) {
          popup->hide();
          return;
        }
        model->setRowCount(result.items.size());
        static const QMap<QString, QString> labels = {
            {"table", "表"},      {"view", "视图"},      {"column", "字段"},
            {"alias", "别名"},    {"function", "函数"},  {"procedure", "过程"}, {"cursor", "游标"},
            {"variable", "变量"}, {"parameter", "例程参数"}, {"keyword", "关键字"}, {"snippet", "模板"},
            {"type", "类型"},     {"schema", "模式"},{"database","数据库"},{"index","索引"},
            {"sequence","序列"},{"trigger","触发器"},{"materializedView","物化视图"},
            {"synonym","同义词"},{"package","包"},{"event","事件"},{"tableGroup","表组"}};
        int row = 0;
        for (const auto &item : result.items) {
          auto *name = new QStandardItem(item.label);
          name->setData(item.insertText, Qt::UserRole);
          name->setData(item.begin, Qt::UserRole + 1);
          name->setData(item.end, Qt::UserRole + 2);
          name->setData(item.cursor, Qt::UserRole + 3);
          name->setData(item.selection, Qt::UserRole + 4);
          auto description = labels.value(item.kind, item.kind);
          if (!item.detail.isEmpty()) description += " · " + item.detail;
          auto summary = description;
          if (!item.comment.isEmpty()) summary += " · " + item.comment.simplified();
          const auto tooltip = item.comment.isEmpty() ? description : description + "\n" + item.comment;
          auto *detail = new QStandardItem(summary);
          const auto tooltipHtml = "<p style=\"white-space:pre-wrap\">" + tooltip.toHtmlEscaped() + "</p>";
          name->setToolTip(tooltipHtml);
          detail->setToolTip(tooltipHtml);
          detail->setForeground(QColor("#778995"));
          model->setItem(row,0,name);
          model->setItem(row++,1,detail);
        }
        completionRevision_ = document()->revision();
        popup->setCurrentIndex(model->index(0, 0));
        popup->scrollToTop();
        diagnosticCard_->hide();
        showCompletionList();
      });
  connect(popup, &QTreeView::clicked, this, [this](const QModelIndex &index) {
    acceptCompletion(index.sibling(index.row(), 0));
  });
  // Typing can scroll the caret into view after the edit event. Hide any
  // previous list while scrolling, but keep the request for the current text.
  connect(verticalScrollBar(), &QScrollBar::valueChanged, popup, &QWidget::hide);
  connect(horizontalScrollBar(), &QScrollBar::valueChanged, popup, &QWidget::hide);
  observeDocument();
  updateMargins();
}
SqlEditor::~SqlEditor() {
  delete completionList_.data();
}

void SqlEditor::acceptCompletion(const QModelIndex &index) {
  if (!index.isValid()) return;
  if (isReadOnly() || document()->revision() != completionRevision_)
    return;
  const auto insert = index.data(Qt::UserRole).toString();
  const auto begin = index.data(Qt::UserRole + 1).toInt(),
             end = index.data(Qt::UserRole + 2).toInt(),
             offset = index.data(Qt::UserRole + 3).toInt(),
             selection = index.data(Qt::UserRole + 4).toInt();
  if (begin < 0 || end < begin ||
      end > document()->characterCount() - 1 || offset < 0 ||
      offset + selection > insert.size())
    return;
  auto cursor = textCursor();
  cursor.beginEditBlock();
  cursor.setPosition(begin);
  cursor.setPosition(end, QTextCursor::KeepAnchor);
  cursor.insertText(insert);
  cursor.endEditBlock();
  cursor.setPosition(begin + offset);
  cursor.setPosition(begin + offset + selection, QTextCursor::KeepAnchor);
  setTextCursor(cursor);
  dismissCompletion();
}

void SqlEditor::dismissCompletion() {
  completionController_->invalidate();
  if (completionList_) completionList_->hide();
}

void SqlEditor::showCompletionList() {
  auto *host = completionList_->parentWidget();
  const bool overlay = host != this;
  const QRect viewportBounds(viewport()->mapTo(host, QPoint{}), viewport()->size());
  auto area = viewportBounds;
  if (overlay) {
    area.setTop(host->rect().top());
    area.setBottom(host->rect().bottom());
  }
  area.adjust(1, 1, -1, -1);
  const auto caret = cursorRect().translated(viewportBounds.topLeft());
  const int gap = overlay ? 4 : qMax(24, fontMetrics().height() + 12);
  const int rowHeight = qMax(fontMetrics().height(), completionList_->sizeHintForRow(0));
  const int frameHeight = 2 * completionList_->frameWidth();
  const int desiredHeight = qMin(7, completionList_->model()->rowCount()) * rowHeight + frameHeight;
  const int below = area.bottom() - caret.bottom() - gap;
  const int above = caret.top() - gap - area.top();
  const bool showBelow = below >= desiredHeight || below >= above;
  const int height = qMin(desiredHeight, showBelow ? below : above);
  // With zero document margin Qt can place the scrolled caret just beyond
  // the horizontal viewport edge. Anchor the popup inside the viewport.
  const auto caretBounds = viewportBounds.adjusted(-2, 0, 2, 0);
  if (!caretBounds.intersects(caret) || height < rowHeight + frameHeight) {
    completionList_->hide();
    return;
  }
  const int width = qMin(560, area.width());
  const int x = qBound(area.left(), caret.left(), area.right() - width + 1);
  const int y = showBelow ? caret.bottom() + gap + 1 : caret.top() - gap - height;
  completionList_->setGeometry(x, y, width, height);
  completionList_->setColumnWidth(0, qMin(220, width / 2));
  completionList_->show();
  completionList_->raise();
}

void SqlEditor::resizeEvent(QResizeEvent *event) {
  SqlTextView::resizeEvent(event);
  if (completionList_ && completionList_->isVisible()) showCompletionList();
}

QColor SqlEditor::paintLineMarker(QPainter &painter, const QTextBlock &block, int top) {
  bool problem = false, note = false, safety = false;
  for (const auto &mark : diagnostics_)
    if (mark.end > block.position() && mark.begin < block.position() + block.length()) {
      problem |= mark.error || mark.metadata;
      note |= !mark.error && !mark.metadata;
      safety |= mark.safety;
    }
  const auto center = top + fontMetrics().height() / 2.0;
  if (problem || note) {
    const QColor color(problem ? "#d00020" : "#b57516");
    painter.setPen(color);
    painter.setBrush(color);
    if (safety && !problem) {
      const QPointF triangle[] = {{6, center - 4}, {2, center + 3}, {10, center + 3}};
      painter.drawConvexPolygon(triangle, 3);
    } else {
      painter.drawEllipse(QPointF(6, center), 2.5, 2.5);
    }
  }
  if (debugGutter_) {
    const auto marker = debugBreakpoints_.constFind(block.blockNumber() + 1);
    if (marker != debugBreakpoints_.cend()) {
      painter.setPen(QPen(QColor("#cc344b"), 1.8));
      painter.setBrush(marker.value().first ? QBrush(QColor("#cc344b")) : QBrush(Qt::NoBrush));
      painter.drawEllipse(QPointF(17, center), 5, 5);
    }
    if (block.blockNumber() + 1 == debugLine_) {
      painter.setBrush(QColor("#d39200"));
      painter.setPen(Qt::NoPen);
      const QPointF arrow[]{{25, double(top + 3)}, {31, center},
                           {25, double(top + fontMetrics().height() - 3)}};
      painter.drawPolygon(arrow, 3);
    }
    return QColor("#9aa8b6");
  }
  return QColor(problem ? "#d00020" : note ? "#a56309" : "#9aa8b6");
}

void SqlEditor::markerClicked(const QTextBlock &block, Qt::KeyboardModifiers modifiers) {
  if (debugGutter_)
    emit debugBreakpointRequested(block.blockNumber() + 1, modifiers.testFlag(Qt::ShiftModifier));
}

QString SqlEditor::markerTooltip(const QTextBlock &block) const {
  const auto marker = debugBreakpoints_.constFind(block.blockNumber() + 1);
  if (marker == debugBreakpoints_.cend())
    return {};
  return QString(marker.value().first ? "已启用断点" : "已禁用断点") +
      (marker.value().second.isEmpty() ? QString{} : "\n" + marker.value().second);
}

void SqlEditor::paintEvent(QPaintEvent *event) {
  if (largeDocument_)
    highlightVisibleSql();
  SqlTextView::paintEvent(event);
  if(debugLine_>0 && !debugError_.isEmpty()){
    auto block=document()->findBlockByNumber(debugLine_-1);
    if(block.isValid()){QPainter hint(viewport());const auto rect=blockBoundingGeometry(block).translated(contentOffset());hint.fillRect(QRectF(0,rect.bottom(),viewport()->width(),fontMetrics().height()+4),QColor("#fff0f2"));hint.setPen(QColor("#b33142"));hint.drawText(QPointF(8,rect.bottom()+fontMetrics().ascent()+2),debugError_.left(150));}
  }
  if (diagnostics_.isEmpty())
    return;
  QPainter painter(viewport());
  painter.setClipRect(event->rect());
  painter.setRenderHint(QPainter::Antialiasing);
  for (auto block = firstVisibleBlock(); block.isValid();
       block = nextVisibleBlock(block)) {
    const auto geometry =
        blockBoundingGeometry(block).translated(contentOffset());
    if (geometry.top() > viewport()->height())
      break;
    if (!block.isVisible() || geometry.bottom() < 0 || !block.layout())
      continue;
    for (const auto &mark : diagnostics_) {
      if (mark.end <= block.position() ||
          mark.begin >= block.position() + block.length())
        continue;
      const bool severe = mark.error || mark.metadata;
      const bool thinWave = severe || mark.warning;
      QPen underline(QColor(severe ? "#d00020" : "#a56309"),
                     thinWave ? 1.3 : 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
      if (!severe)
        underline.setDashPattern({2.0, 0.8});
      painter.setPen(underline);
      for (int i = 0; i < block.layout()->lineCount(); ++i) {
        const auto line = block.layout()->lineAt(i);
        const int begin = qMax(mark.begin - block.position(), line.textStart());
        const int end = qMin(mark.end - block.position(),
                             line.textStart() + line.textLength());
        if (end <= begin)
          continue;
        const auto a = geometry.left() + line.cursorToX(begin),
                   b = geometry.left() + line.cursorToX(end);
        const auto left = qMax<qreal>(-3, qMin(a, b)),
                   right = qMin<qreal>(viewport()->width() + 3, qMax(a, b));
        if (right <= left)
          continue;
        const auto offset = thinWave ? qMin(line.height() - 1.7, line.ascent() + 3.4)
                                     : qMin(line.height() - 2.3, line.ascent() + 2.3);
        const auto y = geometry.top() + line.y() + offset;
        QPainterPath wave;
        wave.moveTo(left, y);
        int direction = 1;
        for (qreal x = left; x < right; x += 4) {
          const auto next = qMin(x + 4, right);
          wave.quadTo((x + next) / 2, y + direction * (thinWave ? 2.0 : 3.0), next, y);
          direction = -direction;
        }
        painter.drawPath(wave);
      }
    }
  }
}
void SqlEditor::keyPressEvent(QKeyEvent *event) {
  if (event->matches(QKeySequence::Find)) {
    showFind();
    return;
  }
  if (event->matches(QKeySequence::Replace)) {
    showFind(true);
    return;
  }
  if (event->matches(QKeySequence::FindNext)) {
    findNext();
    return;
  }
  if (event->matches(QKeySequence::FindPrevious)) {
    findNext(true);
    return;
  }
  if (isReadOnly()) {
    QPlainTextEdit::keyPressEvent(event);
    return;
  }
  if (event->key() == Qt::Key_Escape) {
    dismissCompletion();
    event->accept();
    return;
  }
  if (handleCompletionKey(event))
    return;
  const auto completionShortcut = Qt::ControlModifier
#ifdef Q_OS_MACOS
      | Qt::MetaModifier
#endif
      ;
  if (event->key() == Qt::Key_Space && (event->modifiers() & completionShortcut)) {
    showCompletion();
    return;
  }
  if (event->key() == Qt::Key_Backtab ||
      (event->key() == Qt::Key_Tab &&
       event->modifiers().testFlag(Qt::ShiftModifier))) {
    indentLines(true);
    return;
  }
  if (event->key() == Qt::Key_Tab) {
    if (textCursor().hasSelection())
      indentLines();
    else
      insertPlainText("    ");
    return;
  }
  QPlainTextEdit::keyPressEvent(event);
  if (!(event->modifiers() &
        (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
    requestCompletionForText(event->text());
}

bool SqlEditor::handleCompletionKey(QKeyEvent *event) {
  const auto modifiers = Qt::ControlModifier | Qt::AltModifier |
                         Qt::MetaModifier | Qt::ShiftModifier;
  if (isReadOnly() || !completionList_ || !completionList_->isVisible() || (event->modifiers() & modifiers))
    return false;
  const auto key = event->key();
  if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Tab) {
    const auto selected = completionList_->currentIndex();
    if (selected.isValid() && document()->revision() == completionRevision_)
      acceptCompletion(selected);
    else
      dismissCompletion();
  } else if (key == Qt::Key_Down || key == Qt::Key_Up ||
             key == Qt::Key_PageDown || key == Qt::Key_PageUp) {
    const int step = key == Qt::Key_PageDown || key == Qt::Key_PageUp ? 7 : 1;
    const int direction = key == Qt::Key_Down || key == Qt::Key_PageDown ? 1 : -1;
    const auto *model = completionList_->model();
    const int row = qBound(0, completionList_->currentIndex().row() + direction * step,
                           model->rowCount() - 1);
    const auto selected = model->index(row, 0);
    completionList_->setCurrentIndex(selected);
    completionList_->scrollTo(selected);
  } else {
    return false;
  }
  event->accept();
  return true;
}

void SqlEditor::inputMethodEvent(QInputMethodEvent *event) {
  const auto committed = event->commitString();
  QPlainTextEdit::inputMethodEvent(event);
  requestCompletionForText(committed);
}
void SqlEditor::requestCompletionForText(const QString &inserted) {
  if (largeDocument_ || !completionEnabled_ || isReadOnly() || inserted.isEmpty() ||
      document()->characterCount() > sqlSelectionLimit + 1)
    return;
  const auto caret = textCursor();
  const auto offset = caret.positionInBlock();
  const bool namedArgument = inserted == ">" && offset >= 2 &&
      caret.block().text().mid(offset - 2, 2) == "=>";
  if (inserted == "(" || inserted == "," || namedArgument) {
    completionController_->request(SqlCompletionController::Activation::ColumnList);
    return;
  }
  auto cursor = textCursor();
  cursor.select(QTextCursor::WordUnderCursor);
  const auto word = cursor.selectedText();
  const auto spaceAfterToken = inserted == " " && caret.positionInBlock() >= 2 &&
      !caret.block().text().at(caret.positionInBlock() - 2).isSpace();
  if (inserted == "." || inserted == "%" || inserted == "{" || inserted == ":" ||
      (word.size() >= completionPrefix_ &&
       (inserted.back().isLetterOrNumber() || inserted.back() == '_' ||
        inserted.back() == '@' || inserted.back() == '$' || inserted.back() == '#')) ||
      spaceAfterToken)
    completionController_->request();
}

bool SqlEditor::eventFilter(QObject *watched, QEvent *event) {
  if (event->type() == QEvent::KeyPress || event->type() == QEvent::Hide ||
      (event->type() == QEvent::FocusOut && !diagnosticCard_->underMouse()))
    diagnosticCard_->hide();
  if (event->type() == QEvent::FocusOut || event->type() == QEvent::WindowDeactivate)
    dismissCompletion();
  return QPlainTextEdit::eventFilter(watched, event);
}

void SqlEditor::contextMenuEvent(QContextMenuEvent *event) {
  dismissCompletion();
  quesail::ui::ContextMenu menu(this);
  menu.setObjectName("sqlEditorContextMenu");
  std::unique_ptr<QMenu> standard(createStandardContextMenu());
  quesail::ui::setTextMenuIcons(*standard);
  menu.addActions(standard->actions());
  addFoldActions(menu, *event);
  if (property("aiSelectionAction").toBool() && textCursor().hasSelection()) {
    menu.addSeparator();
    auto *send = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Message, "发送 SQL 选区给 AI",
                                           this, &SqlEditor::aiSelectionRequested);
    send->setObjectName("sendSelectionToAi");
  }
  if (property("querySnippetActions").toBool() && quesail::isMySqlFamily(diagnosticKind_) && !isReadOnly()) {
    menu.addSeparator();
    auto *save = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Save, "将选中 SQL 另存为片段",this,&SqlEditor::saveSnippetRequested);
    save->setObjectName("saveSelectionAsSnippet");
    save->setEnabled(textCursor().hasSelection() && hasBoundedSqlSelection());
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Link, "插入片段引用",this,&SqlEditor::insertSnippetRequested)->setObjectName("insertSnippetReference");
  }
  if (conversionEnabled_ || optimizationEnabled_) menu.addSeparator();
  if (conversionEnabled_) {
    auto *action=quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Compare, "SQL 转换");
    action->setObjectName("editorConvertSql");
    connect(action,&QAction::triggered,this,[this]{
      QTimer::singleShot(0,this,[this]{emit conversionRequested();});
    });
  }
  if (optimizationEnabled_) {
    auto *action=quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Settings, "SQL 本地分析 / 优化");
    action->setObjectName("editorOptimizeSql");
    connect(action,&QAction::triggered,this,[this]{
      QTimer::singleShot(0,this,[this]{emit optimizationRequested();});
    });
  }
  if (debugGutter_) {
    menu.addSeparator();
    if (!property("debugWatchUnavailable").toBool())
      quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Add, "添加监视", this, &SqlEditor::debugWatchRequested);
    auto* breakpoint = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Debug, "切换当前行断点");
    connect(breakpoint, &QAction::triggered, this, [this] {
      emit debugBreakpointRequested(textCursor().blockNumber()+1, false);
    });
  }
  if (debugAssistance_) {
    using Icon = quesail::ui::QuickActionIcon;
    const QStringList labels{"插入调试 SELECT / 输出", "创建调试日志表", "插入日志写入", "分段执行选区"};
    const Icon icons[]{Icon::Debug, Icon::NewTable, Icon::Edit, Icon::Run};
    menu.addSeparator();
    if (splTraceAssistance_ || jdbcTraceAssistance_) {
      quesail::ui::addIconAction(menu, Icon::Debug, splTraceAssistance_ ? "插入 SPL 变量追踪" : "插入变量输出", this,
                                [this] { emit debugAssistRequested(0); });
    } else {
      for (int action = 0; action < labels.size(); ++action)
        quesail::ui::addIconAction(menu, icons[action], labels[action], this,
                                  [this, action] { emit debugAssistRequested(action); });
    }
  }
  menu.execAt(event->globalPos(),this);
  event->accept();
}

void SqlEditor::setHighlightDialect(quesail::sql::compiler::Dialect dialect) {
  if (!largeDocument_)
    setFoldDialect(dialect, displayDialect(dialect), extension_,
                   !quesail::isCommandDatabase(diagnosticKind_));
  if (highlightDialect_ == dialect)
    return;
  highlightDialect_ = dialect;
  highlighter_->setDialect(dialect);
  highlightInvalidated_ = true;
  if (largeDocument_)
    viewport()->update();
  emit highlightDialectChanged();
}
void SqlEditor::setDatabaseContext(const quesail::ConnectionProfile &profile,
                                   const QString &database, const QString &schema) {
  setDiagnosticContext(profile.driver, quesail::metadataDatabase(profile, database), schema, false,
                       quesail::compilerServerVersions(profile));
}

void SqlEditor::setDiagnosticContext(quesail::DatabaseKind kind,
                                     const QString &database,
                                     const QString &schema,
                                     bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions) {
  const auto contextChanged = diagnosticKind_ != kind || diagnosticDatabase_ != database ||
                              serverVersions_.iotdbTable != versions.iotdbTable ||
                              serverVersions_.queryEngine != versions.queryEngine;
  diagnosticKind_ = kind;
  const auto profile = quesail::compilerProfileFor(kind, versions);
  extension_ = profile ? profile->extension : quesail::sql::compiler::SqlExtension::None;
  setHighlightDialect(profile ? profile->dialect : displayDialect(kind));
  highlighter_->setCommandMode(quesail::isCommandDatabase(kind) ? kind : quesail::DatabaseKind::Unknown);
  if (contextChanged) compilerMetadata_.reset();
  diagnosticDatabase_ = database;
  serverVersions_ = versions;
  diagnosticController_->setContext(kind, database, schema, calciteExtensions, versions);
  completionController_->setContext(kind, database, schema, calciteExtensions, versions);
}
void SqlEditor::setQuerySafetyPolicy(const quesail::QuerySafetyPolicy& policy) {
  setLiveSafetyMarks({});
  diagnosticController_->setQuerySafetyPolicy(policy);
}
void SqlEditor::setLiveSafetyMarks(QVector<SqlEditorDiagnostic> marks) {
  if (liveSafetyMarks_.isEmpty() && marks.isEmpty()) return;
  liveSafetyMarks_ = std::move(marks);
  refreshDiagnostics();
}
void SqlEditor::refreshDiagnostics() {
  const bool templates = quesail::isMySqlFamily(diagnosticKind_) && !largeDocument_ && textSnapshot().contains("{{");
  diagnostics_ = templates ? QVector<SqlEditorDiagnostic>{} : localDiagnostics_;
  for (const auto& mark : liveSafetyMarks_) {
    auto duplicate = std::find_if(diagnostics_.begin(), diagnostics_.end(), [&](const auto& old) {
      return old.safety && old.begin == mark.begin && old.end == mark.end;
    });
    if (duplicate == diagnostics_.end()) diagnostics_.push_back(mark);
    else *duplicate = mark;
  }
  const auto status = templates ? QString("查询片段与模板参数将在执行前展开并检查") : liveSafetyMarks_.isEmpty() ? diagnosticStatus_ :
      diagnosticStatus_ + QString(" · %1 处影响范围较大").arg(liveSafetyMarks_.size());
  QToolTip::hideText();
  diagnosticCard_->hide();
  scheduleEditorSelections();
  sqlGutter()->update();
  setAccessibleDescription("SQL 本地检查：" + status);
  emit diagnosticsChanged();
  emit diagnosticStatusChanged(status);
}
void SqlEditor::scheduleEditorSelections() {
  if (selectionUpdatePending_)
    return;
  selectionUpdatePending_ = true;
  QTimer::singleShot(0, this, [this] {
    selectionUpdatePending_ = false;
    updateEditorSelections();
  });
}
void SqlEditor::updateEditorSelections() {
  QList<QTextEdit::ExtraSelection> selections;
  QTextEdit::ExtraSelection line;
  line.format.setBackground(QColor("#f3f7fc"));
  line.format.setProperty(QTextFormat::FullWidthSelection, true);
  line.cursor = textCursor();
  line.cursor.clearSelection();
  selections << line;
  for (const auto &diagnostic : diagnostics_) {
    QTextEdit::ExtraSelection mark;
    mark.cursor = QTextCursor(document());
    mark.cursor.setPosition(diagnostic.begin);
    mark.cursor.setPosition(diagnostic.end, QTextCursor::KeepAnchor);
    // paintEvent owns these waves so Qt does not draw a second underline.
    if (!diagnostic.error && !diagnostic.metadata && !diagnostic.warning) {
      mark.format.setUnderlineStyle(diagnostic.safety ? QTextCharFormat::WaveUnderline
                                                      : QTextCharFormat::DotLine);
      mark.format.setUnderlineColor(QColor("#a56309"));
    }
    mark.format.setBackground(QColor(diagnostic.error || diagnostic.metadata?"#fff0f2":"#fff4d6"));
    selections << mark;
  }
  if(debugLine_>0){auto block=document()->findBlockByNumber(debugLine_-1);if(block.isValid()){QTextEdit::ExtraSelection execution;execution.cursor=QTextCursor(block);execution.format.setProperty(QTextFormat::FullWidthSelection,true);execution.format.setBackground(QColor("#fff0a8"));selections<<execution;}}
  setExtraSelections(selections);
}
QString SqlEditor::diagnosticAtPosition(int position) const {
  QStringList messages;
  for (const auto &mark : diagnostics_)
    if (mark.begin <= position && position < mark.end &&
        !messages.contains(mark.message)) {
      messages << (mark.error      ? "SQL 错误："
                   : mark.metadata ? "元数据提示："
                   : mark.safety   ? "写入风险："
                   : mark.warning  ? "SQL 警告："
                                   : "SQL 检查说明：") +
                      mark.message;
      if (messages.size() == 3)
        break;
    }
  return messages.join("\n\n");
}
bool SqlEditor::viewportEvent(QEvent *event) {
  if (event->type() == QEvent::ToolTip && !diagnostics_.isEmpty()) {
    const auto *help = static_cast<QHelpEvent *>(event);
    auto cursor = cursorForPosition(help->pos());
    const auto rect = cursorRect(cursor);
    int pos = cursor.position();
    if (help->pos().x() < rect.left() && pos > 0)
      --pos;
    const auto block = cursor.block();
    QTextCursor end(block);
    end.movePosition(QTextCursor::EndOfBlock);
    const auto endRect = cursorRect(end);
    const auto text = help->pos().y() >= rect.top() &&
                              help->pos().y() <= rect.bottom() &&
                              help->pos().x() <= endRect.right() + 2
                          ? diagnosticAtPosition(pos)
                          : QString{};
    QToolTip::hideText();
    if (!text.isEmpty() && !completionList_->isVisible()) {
      QStringList messages;bool error=false,metadata=false,safety=false,warning=false;
      for(const auto &mark:diagnostics_)if(mark.begin<=pos && pos<mark.end) {
        error|=mark.error;metadata|=mark.metadata;safety|=mark.safety;warning|=mark.warning;
        if(!messages.contains(mark.message))messages<<mark.message;
        if(messages.size()==3)break;
      }
      const auto title=metadata?QString("对象与元数据检查"):error?QString("SQL 语法与语义错误"):safety?QString("写入风险"):warning?QString("SQL 警告"):QString("SQL 检查说明");
      const auto footer=QString("第 %1 行 · 第 %2 列%3").arg(cursor.blockNumber()+1).arg(cursor.positionInBlock()+1)
        .arg(metadata ? " · 依据本地目录快照" : error || safety ? " · 执行前检查"
                      : warning ? " · 依据当前脚本" : " · 此语法可能尚未覆盖");
      diagnosticCard_->present(title,messages.join("\n\n"),footer,error,
        QRect(viewport()->mapToGlobal(rect.topLeft()),rect.size()));
    } else diagnosticCard_->hide();
    event->accept();
    return true;
  }
  if (event->type()==QEvent::Leave || event->type()==QEvent::Wheel || event->type()==QEvent::MouseButtonPress) {
    QToolTip::hideText();
    if (event->type() == QEvent::Leave) diagnosticCard_->leaveEditor();
    else {
      diagnosticCard_->hide();
      dismissCompletion();
    }
  }
  return QPlainTextEdit::viewportEvent(event);
}

void SqlEditor::applyPreferences(int size, int indent, bool wrap,
                                 bool completion, int prefix) {
  completionEnabled_ = completion;
  completionPrefix_ = qBound(1, prefix, 4);
  completionController_->invalidate();
  indentWidth_ = qBound(1, indent, 8);
  auto fallback = property(sqlLocalFont).value<QFont>();
  fallback.setPointSize(qBound(8, size, 24));
  setProperty(sqlLocalFont, fallback);
  setProperty(sqlLocalIndent, indentWidth_);
  refreshSqlTextAppearance(*this);
  setLineWrapMode(wrap && !largeDocument_ ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
  updateMargins();
  viewport()->update();
}

void SqlEditor::setMetadataSyncState(const QString &state) {
  if (property("metadataSyncState").toString() == state)
    return;
  setProperty("metadataSyncState", state);
  if (!largeDocument_)
    diagnosticController_->invalidate();
}

quesail::sql::compiler::ServerVersionOptions SqlEditor::serverVersions() const {
  return quesail::compilerVersionsWithMetadata(serverVersions_, diagnosticKind_, diagnosticDatabase_, compilerMetadata_);
}

void SqlEditor::setRedisKeys(QVector<QByteArray> keys) {
  completionController_->setRedisKeys(std::move(keys));
}

void SqlEditor::setMetadataSnapshot(quesail::MetadataSnapshotPtr snapshot,
                                    QVector<quesail::MetadataSnapshotPtr> related) {
  compilerMetadata_ = snapshot;
  diagnosticController_->setMetadataSnapshot(snapshot);
  completionController_->setMetadataSnapshot(std::move(snapshot), std::move(related));
}

void SqlEditor::checkDocumentSize(int position) {
  if (!largeDocument_ && (document()->characterCount() > largeTextThreshold + 1 ||
      blockCount() > largeLineCount || document()->findBlock(position).length() > 512 * 1024 + 1))
    enableLargeDocument();
}

bool SqlEditor::hasBoundedSqlSelection() const {
  const auto cursor = textCursor();
  return cursor.selectionEnd() - cursor.selectionStart() > 0 &&
         cursor.selectionEnd() - cursor.selectionStart() <= sqlSelectionLimit;
}

void SqlEditor::enableLargeDocument() {
  if (largeDocument_)
    return;
  largeDocument_ = true;
  disableFolding();
  snapshotDocument_ = nullptr;
  snapshotText_.clear();
  diagnosticController_->setSuspended(true);
  completionController_->invalidate();
  // Defer detaching after a live edit because Qt may still be notifying the
  // regular highlighter. Script loading detaches before inserting any text.
  QTimer::singleShot(0, this, [this] {
    if (highlighter_->document()) {
      highlighter_->setDocument(nullptr);
      viewport()->update();
    }
  });
  QTimer::singleShot(0, this, [this] { setLineWrapMode(QPlainTextEdit::NoWrap); });
  emit largeDocumentChanged(true);
}

namespace {
bool requiresLargeEditor(const QString &text) {
  if (text.size() > SqlEditor::largeTextThreshold)
    return true;
  int lines = 1;
  int start = 0;
  for (int i = 0; i < text.size(); ++i) {
    if (text.at(i) == '\n' || text.at(i) == QChar::ParagraphSeparator) {
      if (++lines > SqlEditor::largeLineCount)
        return true;
      start = i + 1;
    } else if (i - start >= 512 * 1024) {
      return true;
    }
  }
  return false;
}
}

QString SqlEditor::textSnapshot() const {
  const auto *source = document();
  if (snapshotDocument_ != source || snapshotRevision_ != source->revision()) {
    snapshotDocument_ = source;
    snapshotRevision_ = source->revision();
    snapshotText_ = toPlainText();
  }
  return snapshotText_;
}

void SqlEditor::setPlainText(const QString &text) {
  if (!largeDocument_ && requiresLargeEditor(text)) {
    enableLargeDocument();
    highlighter_->setDocument(nullptr);
  }
  SqlTextView::setPlainText(text);
}

void SqlEditor::observeDocument() {
  observeSqlDocument();
  connect(document(), &QTextDocument::contentsChange, this,
          [this](int position, int removed, int added) {
            if (!removed && !added)
              return;
            checkDocumentSize(position);
            if (largeDocument_) {
              highlightInvalidated_ = true;
              viewport()->update();
            }
          });
  connect(document(), &QTextDocument::contentsChanged, this, [this] {
    if (!largeDocument_) {
      diagnosticController_->invalidate();
      completionController_->invalidate();
    }
  });
}

void SqlEditor::installLargeDocument(QTextDocument *source) {
  snapshotDocument_ = nullptr;
  snapshotText_.clear();
  const quesail::OperationTimer elapsed(quesail::TimedOperation::DisplaySqlFile);
  const int top = verticalScrollBar()->value();
  const int left = horizontalScrollBar()->value();
  const auto previousCursor = textCursor();
  const int anchor = previousCursor.anchor();
  const int position = previousCursor.position();
  enableLargeDocument();
  highlighter_->setDocument(nullptr);
  setLineWrapMode(QPlainTextEdit::NoWrap);
  highlightedBlocks_.clear();
  highlightInvalidated_ = true;
  source->setParent(this);
  if (source->defaultFont() != font())
    source->setDefaultFont(font());
  // Qt invalidates cursors from the old document during setDocument().
  setExtraSelections({});
  {
    const QSignalBlocker blockEditorSignals(this);
    setGutterBlockCountHint(source->blockCount());
    // Reserve horizontal space before attaching to avoid relayout when the
    // new line numbers and vertical scrollbar first become visible.
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    updateMargins();
    QPlainTextEdit::setDocument(source);
    setGutterBlockCountHint(0);
  }
  observeDocument();
  setUndoRedoEnabled(true);
  QTextCursor cursor(source);
  cursor.setPosition(qMin(anchor, source->characterCount() - 1));
  cursor.setPosition(qMin(position, source->characterCount() - 1), QTextCursor::KeepAnchor);
  setTextCursor(cursor);
  verticalScrollBar()->setValue(top);
  horizontalScrollBar()->setValue(left);
  updateEditorSelections();
  updateMargins();
  emit sourceDocumentReplaced();
}

void SqlEditor::highlightVisibleSql() {
  if (highlighter_->document())
    return;
  const auto first = firstVisibleBlock();
  auto last = first;
  if (!first.isValid())
    return;
  while (last.next().isValid() &&
         blockBoundingGeometry(last.next()).translated(contentOffset()).top() < viewport()->height())
    last = last.next();
  const int from = first.blockNumber(), through = last.blockNumber();
  if (!highlightInvalidated_ && highlightedBlocks_.size() == through - from + 1 &&
      highlightedBlocks_.contains(from) && highlightedBlocks_.contains(through))
    return;

  const bool wasInvalidated = std::exchange(highlightInvalidated_, false);
  QHash<int, HighlightedBlock> nowVisible;
  nowVisible.reserve(through - from + 1);
  auto start = first;
  bool comment = false;
  if (!wasInvalidated && highlightedBlocks_.contains(from)) {
    comment = highlightedBlocks_.value(from).commentBefore;
  } else if (!wasInvalidated && highlightedBlocks_.contains(from - 1)) {
    comment = highlightedBlocks_.value(from - 1).commentAfter;
  } else {
    for (int i = 0; i < 16 && start.previous().isValid(); ++i)
      start = start.previous();
  }
  const auto dialect = displayDialect(highlightDialect_);
  for (auto block = start; block.isValid() && block.blockNumber() <= through; block = block.next()) {
    const int line = block.blockNumber();
    const auto cached = highlightedBlocks_.constFind(line);
    if (!wasInvalidated && cached != highlightedBlocks_.cend() && cached->commentBefore == comment) {
      nowVisible.insert(line, *cached);
      comment = cached->commentAfter;
      continue;
    }
    QTextCursor prefix(block);
    prefix.setPosition(block.position() + qMin(highlightedLinePrefix, block.length() - 1),
                       QTextCursor::KeepAnchor);
    QVector<QTextLayout::FormatRange> formats;
    const bool visible = block.blockNumber() >= from && block.layout();
    const bool commentBefore = comment;
    comment = highlightSqlBlock(prefix.selectedText(), dialect, comment,
        [&formats, visible](int start, int length, const QColor &color) {
          if (visible) {
            QTextCharFormat format;
            format.setForeground(color);
            formats.append({start, length, format});
          }
        });
    if (visible) {
      block.layout()->setFormats(formats);
      nowVisible.insert(line, {block, commentBefore, comment});
    }
  }
  for (const auto &entry : highlightedBlocks_)
    if (entry.block.isValid() && entry.block.layout() && !nowVisible.contains(entry.block.blockNumber()))
      entry.block.layout()->clearFormats();
  highlightedBlocks_ = std::move(nowVisible);
}

void SqlEditor::setDebugGutterEnabled(bool enabled){debugGutter_=enabled;updateMargins();sqlGutter()->update();}
void SqlEditor::setDebugBreakpoints(const QMap<int, QPair<bool, QString>> &markers) {
  debugBreakpoints_ = markers;
  sqlGutter()->update();
}
void SqlEditor::setDebugExecutionLine(int line,const QString& error){debugLine_=qMax(0,line);if(debugLine_)revealSqlLine(document()->findBlockByNumber(debugLine_-1));debugError_=error;updateEditorSelections();sqlGutter()->update();viewport()->update();}
int SqlEditor::debugLineAt(int y) const { return lineAtViewportY(y); }
