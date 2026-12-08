#include <QSettings>
#include "export_paths.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/local_store.hpp"
#include "sql_formatting.hpp"
#include "application_settings.hpp"
#include "components.hpp"
#include "preferences_widgets.hpp"
#include "editor.hpp"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include "message_dialog.hpp"
#include <QMenu>
#include <QPointer>
#include <QRunnable>
#include <QSaveFile>
#include <QScrollArea>
#include <QSemaphore>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include "ai_model_dialog.hpp"
#include "agent_mcp_settings.hpp"
#include <QTextCursor>
#include <QTextDocument>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <chrono>
#include <memory>
Q_DECLARE_METATYPE(quesail::sql::compiler::FormatResult)
namespace {
namespace sc = quesail::sql::compiler;
constexpr auto previewFormattingPath = "quesailSqlPreviewFormattingPath";
QSemaphore formatSlots(4);
QThreadPool &pool() {
  static QThreadPool p;
  static const bool init = [] {
    p.setMaxThreadCount(2);
    p.setStackSize(quesail::sql::compiler::workerStackBytes);
    p.setExpiryTimeout(10000);
    return true;
  }();
  Q_UNUSED(init);
  return p;
}
QByteArray readConfig(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    throw std::runtime_error(file.errorString().toStdString());
  if (file.size() > 65536)
    throw std::runtime_error("配置文件超过 64 KiB");
  auto bytes = file.read(65537);
  if (bytes.size() > 65536 || file.error() != QFileDevice::NoError)
    throw std::runtime_error("无法完整读取格式配置");
  return bytes;
}
sc::FormatStyle styleFor(const QString &global, const QString &script) {
  sc::FormatStyle style;
  if ((global.endsWith("settings.json") || global.endsWith(".sqlite")))
    style = loadApplicationSettings(global).formatting;
  else if (QFileInfo::exists(global))
    style = sc::parseFormatStyle(readConfig(global).toStdString());
  Q_UNUSED(script);
  return style;
}
class FormatTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  sc::Dialect dialect;
  sc::SqlExtension extension = sc::SqlExtension::None;
  sc::ServerVersionOptions versions;
  QString source, global, script;
  std::optional<sc::FormatStyle> style;
  std::shared_ptr<std::atomic_bool> cancel =
      std::make_shared<std::atomic_bool>(false);
  void run() override {
    const quesail::OperationTimer timing(quesail::TimedOperation::SqlFormat);
    sc::FormatResult result;
    try {
      auto options = sc::FormatOptions{};
      options.language.extension = extension;
      options.language.setServerVersions(versions);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      options.shouldStop = [flag = cancel, deadline] {
        return flag->load() || std::chrono::steady_clock::now() > deadline;
      };
      options.language.limits.sourceBytes = 1024 * 1024;
      const auto bytes = source.toUtf8();
      result =
          sc::formatSql(dialect, bytes.toStdString(),
                        style ? *style : styleFor(global, script), options);
    } catch (const std::exception &error) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, error.what()});
    }
    emit completed(result);
    formatSlots.release();
  }
signals:
  void completed(const sc::FormatResult &);
};
QString resultError(const sc::FormatResult &r) {
  return r.diagnostics.empty()
             ? QString{}
             : QString::fromStdString(r.diagnostics.front().message).left(1024);
}
void registerResult() {
  static const int registered = qRegisterMetaType<sc::FormatResult>();
  Q_UNUSED(registered);
}
QString example(sc::Dialect dialect, int type) {
  if (type == 1)
    return "select t.id,t.name,case when t.score>=60 then '通过' else '待提高' "
           "end as result from students t left join classes c on "
           "c.id=t.class_id where t.active=1 and t.score>0 order by t.id;";
  if (type == 2) {
    QString options;
    if (dialect == sc::Dialect::OceanBase)
      options = " organization index default charset = utf8mb4 row_format = dynamic "
                "compression = 'zstd_1.3.8' replica_num = 1 block_size = 16384";
    else if (dialect == sc::Dialect::MySQL || dialect == sc::Dialect::MariaDB)
      options = " engine = InnoDB default charset = utf8mb4 row_format = dynamic comment = '学生成绩'";
    return "create table students(id integer primary key,name "
           "varchar(80),score decimal(6,2),constraint ck_score check(score>=0))" +
           options + ";insert into students(id,name,score) "
           "values(1,'示例',90),(2,'预览',80);update students set "
           "name='示例',score=95 where id=1;";
  }
  switch (dialect) {
  case sc::Dialect::MySQL:
  case sc::Dialect::MariaDB:
  case sc::Dialect::TiDB:
  case sc::Dialect::OceanBase:
    return "DELIMITER $$\nCREATE PROCEDURE calculate_score(IN score INT,OUT "
           "result INT) BEGIN DECLARE bonus INT DEFAULT 5; IF score>=60 THEN "
           "SET result=score+bonus; ELSE SET result=score; END IF; "
           "END$$\nDELIMITER ;";
  case sc::Dialect::Oracle:
    return "CREATE OR REPLACE FUNCTION calculate_score(score IN NUMBER) RETURN "
           "NUMBER AS result NUMBER; BEGIN IF score>=60 THEN result:=score+5; "
           "ELSE result:=score; END IF; RETURN result; END;\n/";
  case sc::Dialect::SQLServer:
    return "CREATE PROCEDURE calculate_score @score int AS BEGIN IF @score>=60 "
           "BEGIN SELECT @score+5 AS result; END ELSE BEGIN SELECT @score AS "
           "result; END; END;\nGO";
  case sc::Dialect::PostgreSQL:
    return "create function calculate_score(score int) returns int language "
           "plpgsql as $body$declare result int; begin if score>=60 then "
           "result:=score+5; else result:=score; end if; return result; "
           "end;$body$;";
  default:
    return "create trigger update_score after insert on students begin update "
           "totals set score=score+new.score where id=new.id; end;";
  }
}
QString label(const QString &key) {
  static const QMap<QString, QString> names = {
      {"IndentWidth", "缩进宽度"},
      {"ContinuationIndentWidth", "续行缩进"},
      {"TabWidth", "Tab 宽度"},
      {"ColumnLimit", "每行最长字符（0 为不限）"},
      {"KeywordCase", "关键字大小写"},
      {"UseTabs", "使用 Tab 缩进"},
      {"FinalNewline", "文件末尾换行"},
      {"LineEnding", "换行符"},
      {"BlankLinesBetweenStatements", "语句间空行"},
      {"MaxEmptyLines", "保留空行上限"},
      {"SelectList", "SELECT 字段"},
      {"InsertColumns", "INSERT 字段"},
      {"ValuesRows", "VALUES 行"},
      {"UpdateAssignments", "UPDATE 赋值"},
      {"DdlColumns", "DDL 字段"},
      {"DdlOptions", "DDL 对象选项"},
      {"RoutineParameters", "函数 / 过程参数"},
      {"FunctionArguments", "函数调用参数"},
      {"CommaPosition", "逗号位置"},
      {"BreakBeforeClauses", "子句另起一行"},
      {"BreakBeforeJoin", "JOIN 另起一行"},
      {"BreakBeforeBooleanOperators", "AND / OR 另起一行"},
      {"IndentSubqueries", "缩进子查询"},
      {"IndentCaseBranches", "缩进 CASE 分支"},
      {"SpacesAroundOperators", "运算符两侧空格"},
      {"SpaceAfterComma", "逗号后空格"},
      {"SpacesInParentheses", "括号内空格"},
      {"AlignAliases", "对齐 AS 别名"},
      {"AssignmentAlignment", "等号与赋值对齐"},
      {"FormatRoutineBodies", "格式化已识别的 PostgreSQL 美元引号函数体"}};
  return names.value(key, key);
}
} // namespace

void setSqlPreviewFormattingPath(QWidget &window, const QString &settingsPath) {
  window.setProperty(previewFormattingPath, settingsPath);
}

void SqlReadOnlyView::setFormatStyle(const sc::FormatStyle &style) {
  formatStyle_ = style;
  ++formatContext_;
}

void SqlReadOnlyView::setFormattingEnabled(bool enabled) {
  if (formattingEnabled_ == enabled)
    return;
  formattingEnabled_ = enabled;
  ++formatContext_;
  emit formatAvailabilityChanged();
}

bool SqlReadOnlyView::canFormat() const {
  return formattingEnabled_ && !formatting_ && !document()->isEmpty();
}

QWidget *SqlReadOnlyView::withActions(bool showCopy) {
  using Icon = quesail::ui::QuickActionIcon;
  auto *panel = new QWidget(parentWidget());
  auto *layout = new QVBoxLayout(panel);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto *toolbar = new QHBoxLayout;
  quesail::ui::compactToolbarRow(toolbar);
  auto *format = new quesail::ui::Button("格式化 SQL", "formatSqlPreview", Icon::Format);
  format->setToolTip("按当前方言和格式设置重新排版预览");
  toolbar->addWidget(format);
  connect(format, &QToolButton::clicked, this, &SqlReadOnlyView::formatSql);
  if (showCopy) {
    auto *copy = new quesail::ui::Button("复制 SQL", "copySqlPreview", Icon::Copy);
    toolbar->addWidget(copy);
    connect(copy, &QToolButton::clicked, this, &SqlReadOnlyView::copySql);
    connect(this, &QPlainTextEdit::textChanged, copy,
            [this, copy] { copy->setEnabled(!document()->isEmpty()); });
    copy->setEnabled(!document()->isEmpty());
  }
  auto *status = new QLabel;
  status->setObjectName("sqlPreviewStatus");
  status->setTextFormat(Qt::PlainText);
  status->setWordWrap(true);
  toolbar->addWidget(status, 1);
  connect(this, &SqlReadOnlyView::formatStatusChanged, status, &QLabel::setText);
  connect(this, &QPlainTextEdit::textChanged, status, &QLabel::clear);
  const auto updateFormat = [this, format] { format->setEnabled(canFormat()); };
  connect(this, &SqlReadOnlyView::formatAvailabilityChanged, format, updateFormat);
  connect(this, &QPlainTextEdit::textChanged, format, updateFormat);
  updateFormat();
  layout->addLayout(toolbar);
  layout->addWidget(this, 1);
  return panel;
}

void SqlReadOnlyView::copySql() {
  if (!document()->isEmpty())
    QApplication::clipboard()->setText(toPlainText());
}

void SqlReadOnlyView::contextMenuEvent(QContextMenuEvent *event) {
  std::unique_ptr<QMenu> menu(createStandardContextMenu());
  quesail::ui::setTextMenuIcons(*menu);
  addFoldActions(*menu, *event);
  menu->addSeparator();
  auto *format = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Format, "格式化 SQL", this, &SqlReadOnlyView::formatSql);
  auto *copy = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Copy, "复制全部 SQL", this, &SqlReadOnlyView::copySql);
  format->setEnabled(canFormat());
  copy->setEnabled(!document()->isEmpty());
  menu->exec(event->globalPos());
}

void SqlReadOnlyView::formatSql() {
  if (!canFormat())
    return;
  const auto input = toPlainText();
  if (input.toUtf8().size() > 1024 * 1024) {
    emit formatStatusChanged("预览格式化上限为 1 MiB");
    return;
  }
  if (!formatSlots.tryAcquire()) {
    emit formatStatusChanged("格式化任务较多，请稍后重试");
    return;
  }
  registerResult();
  const auto revision = document()->revision();
  const auto context = formatContext_;
  auto *task = new FormatTask;
  task->dialect = dialect_;
  task->extension = extension_;
  task->source = input;
  task->style = formatStyle_;
  for (auto *ancestor = this->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
    const auto path = ancestor->property(previewFormattingPath);
    if (path.isValid()) {
      task->global = path.toString();
      break;
    }
  }
  const auto death = connect(this, &QObject::destroyed,
                             [flag = task->cancel] { flag->store(true); });
  formatting_ = true;
  emit formatAvailabilityChanged();
  emit formatStatusChanged("正在格式化…");
  connect(task, &FormatTask::completed, this, [this, revision, context, death](const sc::FormatResult &result) {
    disconnect(death);
    formatting_ = false;
    emit formatAvailabilityChanged();
    if (document()->revision() != revision || formatContext_ != context) {
      emit formatStatusChanged({});
      return;
    }
    if (!result.ok()) {
      emit formatStatusChanged("格式化失败：" + resultError(result));
      return;
    }
    const auto output = QString::fromStdString(result.sql);
    if (output != toPlainText())
      setPlainText(output);
    emit formatStatusChanged({});
  }, Qt::QueuedConnection);
  pool().start(task);
}

void formatEditorAsync(SqlEditor *editor, sc::Dialect dialect,
                       const QString &globalConfig, const QString &scriptPath,
                       std::function<bool()> contextStillCurrent,
                       std::function<void(const QString &)> finished) {
  if (editor->isReadOnly()) {
    finished("当前编辑器为只读，无法格式化。");
    return;
  }
  if (editor->largeDocument() && !editor->hasBoundedSqlSelection()) {
    finished("大文件模式下，请选中较小的完整 SQL 语句再格式化。");
    return;
  }
  if (editor->property("sqlFormatting").toBool()) {
    finished("正在本地格式化，请稍候。");
    return;
  }
  if (!formatSlots.tryAcquire()) {
    finished("格式化任务较多，请稍后再试。");
    return;
  }
  registerResult();
  auto cursor = editor->textCursor();
  const int begin = cursor.hasSelection() ? cursor.selectionStart() : 0;
  const int textLength = editor->document()->characterCount() - 1;
  const int end = cursor.hasSelection() ? cursor.selectionEnd() : textLength;
  if (end - begin > 1024 * 1024) {
    formatSlots.release();
    finished("格式化上限为 1 MiB，请选中较小的完整语句。");
    return;
  }
  const auto selected = editor->selectedSqlOrAll();
  if (selected.toUtf8().size() > 1024 * 1024) {
    formatSlots.release();
    finished("格式化上限为 1 MiB，请选中较小的完整语句。");
    return;
  }
  const auto revision = editor->document()->revision();
  const auto originalPosition = cursor.position();
  auto *task = new FormatTask;
  task->dialect = dialect;
  task->extension = editor->sqlExtension();
  task->versions = editor->serverVersions();
  task->source = selected;
  task->global = globalConfig;
  task->script = scriptPath;
  auto flag = task->cancel;
  const auto death = QObject::connect(editor, &QObject::destroyed,
                                      [flag] { flag->store(true); });
  editor->setProperty("sqlFormatting", true);
  QObject::connect(
      task, &FormatTask::completed, editor,
      [=](const sc::FormatResult &result) {
        QObject::disconnect(death);
        editor->setProperty("sqlFormatting", false);
        if (editor->document()->revision() != revision ||
            !contextStillCurrent()) {
          finished("编辑内容或连接已变化，已忽略旧的格式化结果。");
          return;
        }
        if (!result.ok()) {
          finished("格式化未修改原文：" + resultError(result));
          return;
        }
        const auto output = QString::fromStdString(result.sql);
        if (output == selected) {
          finished({});
          return;
        }
        int newPosition = begin;
        const auto byte =
            selected.left(qMax(0, originalPosition - begin)).toUtf8().size();
        for (const auto &mapping : result.mapping) {
          if (mapping.before.end >= std::size_t(byte)) {
            const auto offset = std::min<std::size_t>(
                byte > int(mapping.before.begin) ? byte - mapping.before.begin
                                                 : 0,
                mapping.after.end - mapping.after.begin);
            newPosition =
                begin + QString::fromUtf8(result.sql.data(),
                                          int(mapping.after.begin + offset))
                            .size();
            break;
          }
        }
        auto edit = editor->textCursor();
        edit.beginEditBlock();
        edit.setPosition(begin);
        edit.setPosition(end, QTextCursor::KeepAnchor);
        edit.insertText(output);
        edit.endEditBlock();
        edit.setPosition(
            qBound(begin, newPosition, begin + int(output.size())));
        editor->setTextCursor(edit);
        finished({});
      },
      Qt::QueuedConnection);
  finished("正在本地格式化…");
  pool().start(task);
}
struct ApplicationSettingsEditor::State {
  State(QWidget *parent, const QString &path, const ApplicationSettings &initial,
        QHash<QString, quesail::AiProfileSecrets> *secrets, AgentMcpRuntime *runtime)
      : path(path), settings(initial), secrets(secrets ? *secrets : localSecrets),
        localRuntime(runtime ? nullptr : std::make_unique<AgentMcpRuntime>(QFileInfo(path).absolutePath())),
        runtime(runtime ? *runtime : *localRuntime), dialog(parent) {}

  int version() {
    try {
      if (!store && path.endsWith(".sqlite") && QFileInfo(path).isFile())
        store = std::make_unique<quesail::LocalStore>(path);
      return store ? store->dataVersion() : -1;
    } catch (const std::exception &) {
      store.reset();
      aiVersion = mcpVersion = -1;
      return -1;
    }
  }

  const QString path;
  ApplicationSettings settings;
  QHash<QString, quesail::AiProfileSecrets> localSecrets;
  QHash<QString, quesail::AiProfileSecrets> &secrets;
  std::unique_ptr<AgentMcpRuntime> localRuntime;
  AgentMcpRuntime &runtime;
  std::unique_ptr<quesail::LocalStore> store;
  const QVector<quesail::ConnectionProfile> *profiles = nullptr;
  QString connection, database;
  sc::Dialect dialect = sc::Dialect::SQLite;
  std::function<QString()> sample;
  std::function<void(int)> prepare;
  std::function<void()> afterClose;
  QWidget *aiPage = nullptr, *mcpPage = nullptr;
  std::function<bool()> saveAi, saveMcp;
  int aiVersion = -1, mcpVersion = -1;
  bool aiVisited = false, mcpVisited = false, replayGuide = false;
  QTimer debounce;
  quint64 generation = 0;
  std::shared_ptr<std::atomic_bool> cancel;
  quesail::ui::Dialog dialog;
};

ApplicationSettingsEditor::ApplicationSettingsEditor(QWidget *parent, const QString &globalConfig,
    const ApplicationSettings &initial, QHash<QString, quesail::AiProfileSecrets> *secrets, AgentMcpRuntime *runtime)
    : state_(std::make_unique<State>(parent, globalConfig, initial, secrets, runtime)) {
  registerResult();
  auto &state = *state_;
  auto &dialog = state.dialog;
  const auto &settings = state.settings;
  dialog.setWindowTitle("首选项");
  dialog.setObjectName("applicationSettings");
  quesail::ui::applyPreferencesTheme(dialog);
  dialog.setMinimumSize(780, 525);
  dialog.resize(1080, 700);
  using Icon = quesail::ui::QuickActionIcon;
  using quesail::ui::PreferenceForm;
  using quesail::ui::PreferenceSwitch;
  auto *root = new QVBoxLayout(&dialog);
  root->setContentsMargins(0, 0, 0, 0);
  root->setSpacing(0);
  auto *body = new QHBoxLayout;
  body->setSpacing(0);
  root->addLayout(body, 1);

  auto *sidebar = new QFrame;
  sidebar->setObjectName("settingsSidebar");
  sidebar->setFixedWidth(174);
  auto *side = new QVBoxLayout(sidebar);
  side->setContentsMargins(11, 16, 11, 12);
  auto *categories = new quesail::ui::CategoryList;
  categories->setObjectName("settingsCategories");
  categories->setStyleSheet({});
  categories->setAccessibleName("设置分类");
  categories->setIconSize({17, 17});
  const std::pair<const char*, Icon> sections[] = {
      {"常规", Icon::Settings}, {"SQL 编辑器", Icon::Query}, {"查询与结果", Icon::Tables},
      {"SQL 格式化", Icon::Format}, {"元数据", Icon::Database}, {"SQL 分析与优化", Icon::Bi},
      {"SQL 执行安全", Icon::Protection}, {"SSH", Icon::Terminal}, {"数据库命令行", Icon::Terminal},
      {"对象导航", Icon::Folder}, {"AI", Icon::Message}, {"MCP", Icon::Plug}};
  for (const auto& [title, icon] : sections)
    categories->addItem(new QListWidgetItem(quesail::ui::quickActionIcon(icon, false), title));
  side->addWidget(categories);
  body->addWidget(sidebar);

  auto *content = new QWidget;
  content->setObjectName("settingsContent");
  auto *contentLayout = new QVBoxLayout(content);
  contentLayout->setContentsMargins(22, 16, 20, 12);
  contentLayout->setSpacing(14);
  body->addWidget(content, 1);
  auto *header = new QHBoxLayout;
  auto *pageTitle = new QLabel;
  pageTitle->setObjectName("settingsPageTitle");
  auto *search = new quesail::ui::TextInput;
  search->setObjectName("settingsSearch");
  search->setAccessibleName("搜索设置");
  search->setPlaceholderText("搜索设置");
  search->setClearButtonEnabled(true);
  search->setMinimumWidth(220);
  search->setMaximumWidth(330);
  search->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
  header->addWidget(pageTitle);
  header->addStretch();
  header->addWidget(search);
  contentLayout->addLayout(header);
  auto *contentPages = new QStackedWidget;
  contentLayout->addWidget(contentPages, 1);
  auto *settingsPages = new QStackedWidget;
  settingsPages->setObjectName("settingsPages");
  contentPages->addWidget(settingsPages);
  auto *searchResults = new QListWidget;
  searchResults->setObjectName("settingsSearchResults");
  searchResults->setAccessibleName("设置搜索结果");
  searchResults->setIconSize({16, 16});
  searchResults->setTextElideMode(Qt::ElideRight);
  contentPages->addWidget(searchResults);
  auto *emptyResults = new QLabel("未找到匹配的设置");
  emptyResults->setObjectName("preferenceHelp");
  emptyResults->setAlignment(Qt::AlignCenter);
  contentPages->addWidget(emptyResults);

  auto formPage = [&] {
    auto *page = new QWidget;
    page->setObjectName("settingsPage");
    auto *form = new PreferenceForm(page);
    settingsPages->addWidget(quesail::ui::preferenceScroll(page));
    return form;
  };
  auto *general = formPage();
  general->section("启动");
  auto *restore = new PreferenceSwitch("启动时恢复上次的标签和 SQL 草稿");
  restore->setObjectName("settingsRestoreWorkspace");
  restore->setChecked(settings.restoreWorkspace);
  general->addRow(restore);
  auto *updates = new PreferenceSwitch("启动完成后检查更新");
  updates->setObjectName("settingsAutomaticUpdateCheck");
  updates->setChecked(settings.automaticUpdateCheck);
  general->addRow(updates);
  general->section("工作区标签页");
  const auto tabSwitch = [&](const QString& title, const char* name, bool checked) {
    auto* control = new PreferenceSwitch(title);
    control->setObjectName(name);
    control->setChecked(checked);
    general->addRow(control);
    return control;
  };
  auto* compactTabs = tabSwitch("紧凑显示标签页", "settingsCompactWorkspaceTabs", settings.workspaceTabs.compact);
  auto* foldTabs = tabSwitch("空间不足时自动收起标签页", "settingsFoldWorkspaceTabs", settings.workspaceTabs.foldInactive);
  auto* editedTabs = tabSwitch("优先显示未保存的标签页", "settingsPreferEditedWorkspaceTabs", settings.workspaceTabs.keepEditedVisible);
  editedTabs->setEnabled(foldTabs->isChecked());
  QObject::connect(foldTabs, &QAbstractButton::toggled, editedTabs, &QWidget::setEnabled);
  auto* hoverClose = tabSwitch("悬停时显示非当前标签页的关闭按钮", "settingsHoverCloseWorkspaceTabs", settings.workspaceTabs.hoverClose);
  using Insertion = WorkspaceTabSettings::Insertion;
  auto* insertion = new quesail::ui::Select;
  insertion->setObjectName("settingsWorkspaceTabInsertion");
  insertion->addItem("放在末尾", int(Insertion::End));
  insertion->addItem("放在当前标签页右侧", int(Insertion::AfterCurrent));
  insertion->addItem("放在首位（固定标签页之后）", int(Insertion::Start));
  insertion->setCurrentIndex(insertion->findData(int(settings.workspaceTabs.insertion)));
  general->addRow("新标签页位置", insertion);
  auto* newButtonPosition = new quesail::ui::Select;
  newButtonPosition->setObjectName("settingsWorkspaceNewTabButtonPosition");
  newButtonPosition->addItems({"右侧", "左侧"});
  newButtonPosition->setCurrentIndex(settings.workspaceTabs.newButtonOnLeft ? 1 : 0);
  general->addRow("新建查询按钮位置", newButtonPosition);
  auto *directoryRow = new QWidget;
  auto *directoryLayout = new QHBoxLayout(directoryRow);
  directoryLayout->setContentsMargins(0, 0, 0, 0);
  auto *exportDirectory = new quesail::ui::TextInput(settings.exportDirectory);
  exportDirectory->setObjectName("settingsExportDirectory");
  exportDirectory->setPlaceholderText(QDir::toNativeSeparators(quesail::ui::systemDownloadDirectory()));
  auto *chooseDirectory = new quesail::ui::PushButton("选择");
  auto *resetDirectory = new quesail::ui::PushButton("使用系统默认");
  resetDirectory->setObjectName("settingsResetExportDirectory");
  directoryLayout->addWidget(exportDirectory, 1);
  directoryLayout->addWidget(chooseDirectory);
  directoryLayout->addWidget(resetDirectory);
  directoryRow->setFocusProxy(exportDirectory);
  general->section("文件位置");
  general->addRow("导出与下载保存目录", directoryRow, {}, true);
  QObject::connect(chooseDirectory, &QPushButton::clicked, &dialog, [&dialog, exportDirectory] {
    const auto current = exportDirectory->text().trimmed();
    const auto chosen = QFileDialog::getExistingDirectory(&dialog, "选择默认保存目录",
        QFileInfo(current).isDir() ? current : quesail::ui::systemDownloadDirectory());
    if (!chosen.isEmpty())
      exportDirectory->setText(QDir::toNativeSeparators(chosen));
  });
  QObject::connect(resetDirectory, &QPushButton::clicked, exportDirectory, &QLineEdit::clear);
  auto *editor = formPage();
  editor->section("字体与排版");
  auto *family = new quesail::ui::Select;
  family->setObjectName("settingsEditorFontFamily");
  family->setAccessibleName("SQL 字体");
  family->addItem("使用默认等宽字体", QString{});
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  const auto fontFamilies = QFontDatabase::families();
#else
  const auto fontFamilies = QFontDatabase().families();
#endif
  for (const auto &name : fontFamilies)
    family->addItem(name, name);
  auto selectedFamily = family->findData(settings.editorFontFamily);
  if (selectedFamily < 0) {
    family->addItem(settings.editorFontFamily + "（当前系统未安装）", settings.editorFontFamily);
    selectedFamily = family->count() - 1;
  }
  family->setCurrentIndex(selectedFamily);
  editor->addRow("SQL 字体", family);
  auto *font = new quesail::ui::NumberInput;
  font->setObjectName("settingsEditorFontSize");
  font->setRange(8, 24);
  font->setValue(settings.editorFontSize);
  editor->addRow("SQL 字号（pt）", font);
  auto *indent = new quesail::ui::NumberInput;
  indent->setObjectName("settingsEditorIndentWidth");
  indent->setRange(1, 8);
  indent->setValue(settings.editorIndentWidth);
  editor->addRow("Tab / 编辑缩进宽度", indent);
  auto *wrap = new PreferenceSwitch("自动换行");
  wrap->setObjectName("settingsEditorWordWrap");
  wrap->setChecked(settings.editorWordWrap);
  editor->addRow(wrap);
  auto *completion = new PreferenceSwitch("输入时自动显示上下文补全");
  completion->setObjectName("settingsEditorCompletion");
  completion->setChecked(settings.editorCompletion);

  auto *prefix = new quesail::ui::NumberInput;
  prefix->setObjectName("settingsCompletionMinPrefix");
  prefix->setRange(1, 4);
  prefix->setValue(settings.completionMinPrefix);
  auto *appearancePreview = new SqlReadOnlyView;
  appearancePreview->setObjectName("settingsSqlAppearancePreview");
  appearancePreview->setFormattingEnabled(false);
  appearancePreview->setFixedHeight(108);
  appearancePreview->setSourceSql("-- SQL 字体预览\nSELECT '数据库' AS name, 42 AS value;");
  editor->addRow("字体预览", appearancePreview, {}, true);
  const auto refreshAppearance = [=, &dialog] {
    setSqlTextAppearance(dialog, family->currentData().toString(), font->value(), indent->value());
  };
  QObject::connect(family, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, refreshAppearance);
  QObject::connect(font, QOverload<int>::of(&QSpinBox::valueChanged), &dialog, refreshAppearance);
  QObject::connect(indent, QOverload<int>::of(&QSpinBox::valueChanged), &dialog, refreshAppearance);
  refreshAppearance();
  auto *appearanceNote = new QLabel("字体和字号应用于查询、编辑器、SQL 预览与执行消息。");
  appearanceNote->setWordWrap(true);
  editor->addNote(appearanceNote);
  editor->section("补全");
  editor->addRow(completion, "按 Ctrl+Space 可手动触发。");
  editor->addRow("自动补全的最短前缀", prefix);
  editor->section("数据库调试");
  auto *debugKeymap = new quesail::ui::Select;
  debugKeymap->setObjectName("settingsDebugKeymap");
  debugKeymap->addItems({"VS Code（F5 / F10 / F11）", "传统 IDE（F9 / F8 / F7）"});
  debugKeymap->setCurrentIndex(QSettings().value("debugger/keymap",0).toInt()==1?1:0);
  editor->addRow("数据库调试快捷键",debugKeymap);
  auto *replayDebugGuide = new quesail::ui::PushButton("下次打开调试时重播三步引导");
  replayDebugGuide->setObjectName("settingsReplayDebugGuide");
  editor->addRow("调试引导", replayDebugGuide);
  QObject::connect(replayDebugGuide, &QPushButton::clicked, &dialog, [&state, replayDebugGuide] {
    state.replayGuide = true;
    replayDebugGuide->setText("将在下次打开调试时显示");
  });
  auto *query = formPage();
  query->section("新查询默认值");
  auto *rowLimit = new quesail::ui::Select;
  rowLimit->setObjectName("settingsQueryRowLimit");
  for (int n : {1000, 5000, 10000})
    rowLimit->addItem(QString::number(n) + " 行", n);
  rowLimit->setCurrentIndex(rowLimit->findData(settings.queryRowLimit));
  query->addRow("新查询默认缓存行数", rowLimit);
  auto *resultLayout = new quesail::ui::Select;
  resultLayout->setObjectName("settingsResultLayout");
  resultLayout->addItems({"结果在下方", "结果在右侧"});
  resultLayout->setCurrentIndex(settings.resultsBeside ? 1 : 0);
  query->addRow("结果布局", resultLayout, "新建查询使用此布局。");
  query->section("SQL 执行上限");
  auto *queryStatements = new quesail::ui::NumberInput;
  queryStatements->setObjectName("settingsQueryStatementLimit");
  queryStatements->setRange(1, quesail::sql::maxQueryStatements);
  queryStatements->setValue(settings.queryStatementLimit);
  queryStatements->setSuffix(" 条");
  query->addRow("查询页每次最多执行", queryStatements, "适用于一次运行的 SQL 批次。");
  auto *fileStatements = new quesail::ui::NumberInput;
  fileStatements->setObjectName("settingsSqlFileStatementLimit");
  fileStatements->setRange(1, quesail::maxSqlFileStatements);
  fileStatements->setValue(settings.sqlFileStatementLimit);
  fileStatements->setSuffix(" 条");
  query->addRow("每个 SQL 文件最多执行", fileStatements, "适用于从连接、数据库或模式执行的 SQL 文件。");
  auto *formatting = new QWidget;
  auto *layout = new QVBoxLayout(formatting);
  formatting->setObjectName("settingsPage");
  layout->setContentsMargins(2, 3, 0, 5);
  layout->setSpacing(9);
  settingsPages->addWidget(formatting);
  auto *metadata = formPage();
  metadata->section("目录缓存");
  auto *autoMetadata = new PreferenceSwitch("自动更新已连接数据库的元数据");
  autoMetadata->setObjectName("settingsAutoMetadata");
  autoMetadata->setChecked(settings.autoMetadata);
  metadata->addRow(autoMetadata, "仅刷新已打开的连接。缓存过期后暂停缺失对象检查。");
  auto *cost = formPage();
  cost->section("规划预算");
  auto numberSetting = [&](const QString &label, const QString &key, int min,
                           int max, int value) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(key);
    input->setRange(min, max);
    input->setValue(value);
    cost->addRow(label, input);
    return input;
  };
  auto *assumed =
      numberSetting("缺少统计时的表行数", "settingsOptimizerAssumedRows", 0,
                    1000000000, settings.optimizerAssumedRows);
  auto *operatorMemory =
      numberSetting("算子内存预算（MiB）", "settingsOptimizerMemoryMiB", 1,
                    4096, settings.optimizerMemoryMiB);
  auto *planningTime =
      numberSetting("搜索时间上限（ms）", "settingsOptimizerTimeMs", 50, 10000,
                    settings.optimizerTimeMs);
  auto *groups = numberSetting("Memo 等价组上限", "settingsOptimizerGroups", 32,
                               8192, settings.optimizerGroups);
  auto *memoMemory =
      numberSetting("搜索空间预算（MiB）", "settingsOptimizerMemoMiB", 1, 256,
                    settings.optimizerMemoMiB);
  cost->section("成本权重");
  auto weightSetting = [&](const QString &label, const QString &key,
                           double value) {
    auto *input = new quesail::ui::DecimalInput;
    input->setObjectName(key);
    input->setRange(0, 1000000);
    input->setDecimals(6);
    input->setValue(value);
    cost->addRow(label, input);
    return input;
  };
  auto *cpuWeight = weightSetting("CPU 相对权重", "settingsOptimizerCpuWeight",
                                  settings.optimizerCpuWeight);
  auto *ioWeight = weightSetting("页 I/O 相对权重", "settingsOptimizerIoWeight",
                                 settings.optimizerIoWeight);
  auto *memoryWeight =
      weightSetting("内存相对权重 / 字节", "settingsOptimizerMemoryWeight",
                    settings.optimizerMemoryWeight);
  cost->section("优化规则");
  auto ruleSetting = [&](const QString &label, const QString &key, bool value) {
    auto *input = new PreferenceSwitch(label);
    input->setObjectName(key);
    input->setChecked(value);
    cost->addRow(input);
    return input;
  };
  auto *filterRule = ruleSetting("过滤优化", "settingsOptimizerFilterPushdown",
                                 settings.optimizerFilterPushdown);
  filterRule->setToolTip("过滤下推、恒真条件移除和受限的常量空结果化简。");
  auto *commuteRule = ruleSetting("内连接交换", "settingsOptimizerJoinCommute",
                                  settings.optimizerJoinCommute);
  auto *associateRule =
      ruleSetting("内连接结合", "settingsOptimizerJoinAssociate",
                  settings.optimizerJoinAssociate);
  auto *hepRule=ruleSetting("启发式规则预处理（Hep）","settingsOptimizerHep",settings.optimizerHep);
  hepRule->setToolTip("有界规则程序：合并过滤、移除恒等投影 / 重复排序、合并常量分页、按已知唯一键移除冗余 DISTINCT。");
  auto *costNote = new QLabel(
      "这些默认值应用于之后打开的本地优化窗口。成本是通用相对值，不是毫秒或服务"
      "端 "
      "COST；达到预算会保留已完成的计划。目录统计在已连接时随元数据静默更新。");
  costNote->setWordWrap(true);
  cost->addNote(costNote);
  auto *safety = formPage();
  safety->section("执行保护");
  const auto safetyToggle = [&](const QString &text, const char* name, bool checked) {
    auto *box = new PreferenceSwitch(text);
    box->setObjectName(name);
    box->setChecked(checked);
    safety->addRow(box);
    return box;
  };
  const auto safetyNumber = [&](const QString &label, const char* name, int value,
                                int minimum, int maximum, const QString &suffix) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(name);
    input->setRange(minimum, maximum);
    input->setValue(value);
    input->setSuffix(suffix);
    safety->addRow(label, input);
    return input;
  };
  const auto &risk = settings.querySafety;
  auto *safetyEnabled = safetyToggle("启用写入风险检查", "settingsSqlSafetyEnabled", risk.enabled);
  auto *safetyWarnings = safetyToggle("在编辑器显示波浪线和行号标记", "settingsSqlSafetyWarnings", risk.warnings);
  auto *safetyConfirm = safetyToggle("危险语句执行前要求确认", "settingsSqlSafetyConfirm", risk.confirm);
  auto *safetyBeforeRun = safetyToggle("执行前只读预查影响范围", "settingsSqlSafetyBeforeRun", risk.previewBeforeRun);
  auto *safetyWhileEditing = safetyToggle("停止输入后预查当前已连接的查询", "settingsSqlSafetyWhileEditing", risk.previewWhileEditing);
  auto *safetyUnmeasured = safetyToggle("范围无法预查时也要求确认", "settingsSqlSafetyUnmeasured", risk.confirmUnmeasured);
  safety->section("预查阈值");
  auto *safetyRows = safetyNumber("匹配行数达到", "settingsSqlSafetyRows", risk.rowThreshold, 1, 10000, " 行");
  auto *safetyPercent = safetyNumber("匹配比例达到", "settingsSqlSafetyPercent", risk.percentThreshold, 50, 100, " %");
  auto *safetyTimeout = safetyNumber("本次预查最多等待", "settingsSqlSafetyTimeout", risk.timeoutMs, 250, 10000, " ms");
  auto *safetyNote = new QLabel("预查使用独立会话，结果可能随并发写入变化。含前序语句、临时对象或未提交事务时，只做能确认的静态检查。");
  safetyNote->setWordWrap(true);
  safety->addNote(safetyNote);
  const auto updateSafety = [=] {
    const bool enabled = safetyEnabled->isChecked();
    const bool probe = enabled && (safetyBeforeRun->isChecked() || safetyWhileEditing->isChecked());
    for (auto *control : {safetyWarnings, safetyConfirm, safetyBeforeRun, safetyWhileEditing})
      control->setEnabled(enabled);
    safetyUnmeasured->setEnabled(enabled && safetyConfirm->isChecked() && safetyBeforeRun->isChecked());
    safetyRows->setEnabled(enabled);
    safetyPercent->setEnabled(probe);
    safetyTimeout->setEnabled(probe);
  };
  for (auto *box : {safetyEnabled, safetyConfirm, safetyBeforeRun, safetyWhileEditing})
    QObject::connect(box, &QCheckBox::toggled, &dialog, updateSafety);
  updateSafety();

  auto *ssh = formPage();
  ssh->section("SSH 会话默认值");
  const auto sshNumber = [&](const QString &label, const char *name, int value, int minimum, int maximum) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(name);
    input->setRange(minimum, maximum);
    input->setValue(value);
    input->setSuffix(" 秒");
    ssh->addRow(label, input);
    return input;
  };
  auto *sshConnect = sshNumber("连接超时", "settingsSshConnectTimeout", settings.sshDefaults.connectTimeout, 1, 60);
  auto *sshOperation = sshNumber("操作超时", "settingsSshOperationTimeout", settings.sshDefaults.operationTimeout, 1, 300);
  auto *sshKeepAlive = sshNumber("保活间隔", "settingsSshKeepAlive", settings.sshDefaults.keepAliveSeconds, 0, 3600);
  sshKeepAlive->setSpecialValueText("关闭");
  sshKeepAlive->setToolTip("Keepalive。设为关闭时停止发送 SSH 保活消息。");
  auto *sshCompression = new PreferenceSwitch("启用 SSH 压缩");
  sshCompression->setObjectName("settingsSshCompression");
  sshCompression->setChecked(settings.sshDefaults.compression);
  ssh->addRow(sshCompression);
  auto *sshNote = new QLabel("默认值用于新打开的 SSH 会话。每个连接可在自己的设置中覆盖这些值。");
  sshNote->setWordWrap(true);
  ssh->addNote(sshNote);
  ssh->section("终端光标");
  auto *sshCursor = new quesail::ui::Select;
  sshCursor->setObjectName("settingsSshCursorStyle");
  sshCursor->addItem("跟随远端", int(SshCursorStyle::Remote));
  sshCursor->addItem("方块 (Block)", int(SshCursorStyle::Block));
  sshCursor->addItem("竖线 (Line)", int(SshCursorStyle::Bar));
  sshCursor->addItem("下划线 (Underline)", int(SshCursorStyle::Underline));
  sshCursor->setCurrentIndex(sshCursor->findData(int(settings.sshCursorStyle)));
  ssh->addRow("光标样式", sshCursor);
  auto *sshBlink = new PreferenceSwitch("光标闪烁");
  sshBlink->setObjectName("settingsSshCursorBlink");
  sshBlink->setChecked(settings.sshCursorBlink);
  ssh->addRow(sshBlink);

  auto *console = formPage();
  using Console = DatabaseConsoleSettings;
  const auto consoleNumber = [&](const QString &label, const char *name, int value,
                                 int minimum, int maximum, const QString &suffix) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(name);
    input->setRange(minimum, maximum);
    input->setValue(value);
    input->setSuffix(suffix);
    console->addRow(label, input);
    return input;
  };
  const auto &consoleSettings = settings.databaseConsole;
  console->section("输入");
  auto *consoleInputFont = consoleNumber("输入字号", "settingsConsoleInputFontSize", consoleSettings.inputFontSize,
                                        Console::minFontSize, Console::maxFontSize, " pt");
  auto *consoleInputLines = consoleNumber("单条命令最多行数", "settingsConsoleInputLines", consoleSettings.inputLines,
                                         1, Console::maxInputLines, " 行");
  console->section("输出");
  auto *consoleOutputFont = consoleNumber("输出字号", "settingsConsoleOutputFontSize", consoleSettings.outputFontSize,
                                         Console::minFontSize, Console::maxFontSize, " pt");
  auto *consoleResultRows = consoleNumber("每个查询结果最多显示行数", "settingsConsoleResultRows", consoleSettings.resultRows,
                                         1, Console::maxResultRows, " 行");
  auto *consoleRetainedLines = consoleNumber("保留的输出行数", "settingsConsoleRetainedLines", consoleSettings.retainedLines,
                                             1, Console::maxRetainedLines, " 行");
  auto *consoleNote = new QLabel("输出包含执行过的命令、结果和错误。达到保留上限后，最早的输出会被清除。");
  consoleNote->setWordWrap(true);
  console->addNote(consoleNote);

  auto *navigation = formPage();
  navigation->section("导航树");
  const auto navigationSwitch = [navigation](const QString &label, const char *name, bool checked) {
    auto *option = new PreferenceSwitch(label);
    option->setObjectName(name);
    option->setChecked(checked);
    navigation->addRow(option);
    return option;
  };
  const auto &navigationSettings = settings.objectNavigation;
  auto *showSystemObjects = navigationSwitch("显示系统对象", "settingsNavigationShowSystemObjects",
                                              navigationSettings.showSystemObjects);
  auto *showColumns = navigationSwitch("显示字段", "settingsNavigationShowColumns",
                                         navigationSettings.showColumns);
  auto *showCounts = navigationSwitch("显示对象数量", "settingsNavigationShowCounts",
                                        navigationSettings.showCounts);
  auto *prefetchCounts = navigationSwitch("展开父节点时提前读取子目录数量",
                                         "settingsNavigationPrefetchCounts", navigationSettings.prefetchCounts);
  prefetchCounts->setEnabled(showCounts->isChecked());
  QObject::connect(showCounts, &QCheckBox::toggled, prefetchCounts, &QWidget::setEnabled);
  auto *showComments = navigationSwitch("显示对象注释", "settingsNavigationShowComments",
                                          navigationSettings.showComments);

  auto *split = new quesail::ui::PreferencePreviewSplit;
  auto *formatOptions = new QWidget;
  auto *optionsLayout = new QVBoxLayout(formatOptions);
  optionsLayout->setContentsMargins(0, 0, 0, 0);
  optionsLayout->setSpacing(9);
  auto *top = new QHBoxLayout;
  auto *preset = new quesail::ui::Select;
  preset->addItem("易读", "Readable");
  preset->addItem("紧凑", "Compact");
  preset->addItem("展开", "Expanded");
  preset->setObjectName("formatPreset");
  preset->setAccessibleName("格式预设");
  top->addWidget(new QLabel("格式预设"));
  top->addWidget(preset);
  auto *reset = new quesail::ui::Button("应用预设", "applyFormatPreset", Icon::Check);
  top->addWidget(reset);
  top->addStretch();
  optionsLayout->addLayout(top);
  auto *pages = new QTabWidget;
  pages->setObjectName("formatCategoryTabs");
  pages->tabBar()->setObjectName("preferenceFormatTabs");
  optionsLayout->addWidget(pages, 1);
  split->addWidget(formatOptions);

  QVector<PreferenceForm *> forms;
  for (const QString &title : QStringList{"基本样式", "字段与列表", "换行与间距", "函数与存储过程"}) {
    auto *page = new QWidget;
    page->setObjectName("settingsPage");
    forms.append(new PreferenceForm(page));
    pages->addTab(quesail::ui::preferenceScroll(page), title);
  }
  auto *previewCard = new QFrame;
  previewCard->setObjectName("settingsPreviewCard");
  auto *previewLayout = new QVBoxLayout(previewCard);
  previewLayout->setContentsMargins(10, 9, 10, 10);
  previewLayout->setSpacing(5);
  auto *previewHeader = new QHBoxLayout;
  auto *previewTitle = new QLabel("SQL 预览");
  previewTitle->setObjectName("preferenceSection");
  auto *previewSource = new quesail::ui::Select;
  previewSource->setObjectName("formatPreviewSource");
  previewSource->setAccessibleName("预览内容");
  previewSource->addItems(
      {"当前 SQL", "查询示例", "DML / DDL 示例", "函数 / 存储过程示例"});
  previewHeader->addWidget(previewTitle);
  previewHeader->addStretch();
  previewHeader->addWidget(previewSource);
  previewLayout->addLayout(previewHeader);
  auto *preview = new SqlReadOnlyView;
  preview->setObjectName("formatPreview");
  preview->setMinimumHeight(82);
  previewLayout->addWidget(preview->withActions(), 1);
  auto *status = new QLabel;
  status->setObjectName("preferenceHelp");
  status->setWordWrap(true);
  previewLayout->addWidget(status);
  auto *note = new QLabel("保存后应用于 SQL 格式化。预览在本地生成。");
  note->setObjectName("preferenceHelp");
  note->setWordWrap(true);
  previewLayout->addWidget(note);
  split->addWidget(previewCard);
  split->setSizes({305, 215});
  layout->addWidget(split, 1);

  auto *aiScroll = quesail::ui::preferenceScroll(new QWidget);
  aiScroll->setProperty("preferenceTitle", "AI 模型配置");
  aiScroll->setProperty("preferenceDetail", "API 密钥 Claude Codex 重试 查询结果 目标编辑器 SQL 执行上限 语句 审核 Skill 全局指令 Prompt 模板");
  settingsPages->addWidget(aiScroll);
  auto *mcpContainer = new QWidget;
  auto *mcpLayout = new QVBoxLayout(mcpContainer);
  mcpLayout->setContentsMargins(0, 0, 0, 0);
  mcpContainer->setProperty("preferenceTitle", "MCP 服务与权限");
  mcpContainer->setProperty("preferenceDetail", "stdio HTTP Codex Claude Cursor VS Code 工具能力 调用历史 查询超时 语句上限 连接授权 数据库范围");
  settingsPages->addWidget(mcpContainer);

  const auto loadPage = [&state, aiScroll, mcpLayout](int category) {
    if (!state.profiles) return;
    if (category == aiSettingsCategory && !state.aiVisited) {
      const int version = state.version();
      if (!state.aiPage) {
        state.aiPage = createAiModelsPage(state.path, state.secrets, state.saveAi);
        aiScroll->setWidget(state.aiPage);
      } else if (version < 0 || version != state.aiVersion) {
        reloadAiModelsPage(state.aiPage);
      }
      state.aiVersion = version;
      state.aiVisited = true;
    }
    if (category == mcpSettingsCategory && !state.mcpVisited) {
      const int version = state.version();
      if (!state.mcpPage || !reuseAgentMcpSettings(state.mcpPage, *state.profiles,
              version < 0 || version != state.mcpVersion, state.connection, state.database)) {
        delete state.mcpPage;
        state.mcpPage = createAgentMcpSettings(state.runtime, *state.profiles, state.saveMcp,
                                              state.connection, state.database);
        mcpLayout->addWidget(state.mcpPage);
      }
      state.mcpVersion = version;
      state.mcpVisited = true;
    }
  };

  auto *footer = new QFrame;
  footer->setObjectName("settingsFooter");
  auto *footerLayout = new QHBoxLayout(footer);
  footerLayout->setContentsMargins(16, 9, 19, 9);
  auto *buttons = new quesail::ui::FormButtons;
  for (auto *button : buttons->buttons()) {
    if (auto *push = qobject_cast<QPushButton*>(button)) {
      push->setAutoDefault(false);
      push->setDefault(false);
    }
  }
  footerLayout->addStretch();
  footerLayout->addWidget(buttons);
  root->addWidget(footer);
  QMap<QString, QWidget *> controls;
  auto configLines =
      QString::fromStdString(sc::dumpFormatStyle({})).split('\n');
  for (const auto &line : configLines) {
    if (line.startsWith('#') || !line.contains(':') ||
        line.startsWith("BasedOnStyle:"))
      continue;
    const auto key = line.section(':', 0, 0),
               value = line.section(':', 1).trimmed();
    QWidget *control = nullptr;
    if (value == "true" || value == "false")
      control = new PreferenceSwitch;
    else if (!value.isEmpty() && value.front().isDigit()) {
      auto *spin = new quesail::ui::NumberInput;
      spin->setRange(key == "IndentWidth" || key == "TabWidth" ? 1 : 0,
                     key == "ColumnLimit"               ? 240
                     : key == "ContinuationIndentWidth" ? 16
                     : key.contains("Lines")            ? 3
                                                        : 8);
      control = spin;
    } else {
      auto *combo = new quesail::ui::Select;
      if (key == "KeywordCase") {
        combo->addItem("保留原样", "Preserve");
        combo->addItem("大写", "Upper");
        combo->addItem("小写", "Lower");
      } else if (key == "AssignmentAlignment") {
        combo->addItem("不补齐空格", "None");
        combo->addItem("对齐等号", "Equals");
        combo->addItem("对齐等号，值右对齐", "EqualsAndValues");
      } else if (key == "CommaPosition") {
        combo->addItem("行末", "Trailing");
        combo->addItem("行首", "Leading");
      } else if (key == "LineEnding") {
        combo->addItem("保留原样", "Preserve");
        combo->addItem("LF", "LF");
        combo->addItem("CRLF", "CRLF");
      } else {
        combo->addItem("同一行", "Inline");
        combo->addItem("按行宽换行", "Fit");
        combo->addItem("每项一行", "Vertical");
      }
      control = combo;
    }
    if (key == "ColumnLimit")
      control->setToolTip("在 SQL 允许换行的位置限制行宽。长字符串、标识符和其他不可拆开的内容可能超过限制。");
    control->setObjectName("format" + key);
    controls.insert(key, control);
    int tab = key == "RoutineParameters" || key == "FormatRoutineBodies" ? 3
              : (key.contains("List") || key.contains("Columns") ||
                 key == "ValuesRows" || key == "UpdateAssignments" || key == "DdlOptions" ||
                 key == "FunctionArguments" || key == "CommaPosition")
                  ? 1
              : (key.startsWith("Break") || key.startsWith("IndentS") ||
                 key.startsWith("IndentC") || key.startsWith("Space") ||
                 key.startsWith("Align") || key == "AssignmentAlignment")
                  ? 2
                  : 0;
    forms[tab]->addRow(label(key), control);
  }
  struct SettingMatch {
    int category;
    int formatTab;
    QWidget* row;
    QString title;
    QString terms;
  };
  QVector<SettingMatch> settingMatches;
  for (int i = 0; i < settingsPages->count(); ++i) {
    const auto name = categories->item(i)->text();
    settingMatches.push_back({i, -1, nullptr, name, name});
    auto *page = settingsPages->widget(i);
    auto rows = page->findChildren<QWidget*>();
    rows.prepend(page);
    for (auto *row : rows) {
      const auto title = row->property("preferenceTitle").toString();
      if (title.isEmpty()) continue;
      int tab = -1;
      for (int j = 0; j < pages->count(); ++j) {
        if (pages->widget(j)->isAncestorOf(row)) {
          tab = j;
          break;
        }
      }
      const auto detail = row->property("preferenceDetail").toString();
      const auto section = tab >= 0 ? name + " · " + pages->tabText(tab) : name;
      const auto* target = row->focusProxy();
      const auto help = target ? target->toolTip() : QString{};
      settingMatches.push_back({i, tab, row, title + "    ·    " + section, title + ' ' + detail + ' ' + help});
    }
  }

  const auto showCategory = [=](int index) {
    if (index < 0) return;
    loadPage(index);
    contentPages->setCurrentWidget(settingsPages);
    settingsPages->setCurrentIndex(index);
    pageTitle->setText(categories->item(index)->text());
  };
  QObject::connect(categories, &QListWidget::currentRowChanged, &dialog, [=](int index) {
    search->clear();
    showCategory(index);
  });
  QObject::connect(search, &QLineEdit::textChanged, &dialog, [=](const QString& text) {
    const auto words = text.simplified().split(' ', Qt::SkipEmptyParts);
    if (words.isEmpty()) {
      showCategory(categories->currentRow());
      return;
    }
    searchResults->clear();
    for (int i = 0; i < settingMatches.size(); ++i) {
      const auto& item = settingMatches.at(i);
      const auto matched = std::all_of(words.cbegin(), words.cend(), [&](const QString& word) {
        return item.terms.contains(word, Qt::CaseInsensitive);
      });
      if (!matched) continue;
      auto *result = new QListWidgetItem(categories->item(item.category)->icon(), item.title);
      result->setData(Qt::UserRole, i);
      searchResults->addItem(result);
    }
    pageTitle->setText("搜索结果");
    if (searchResults->count()) {
      searchResults->setCurrentRow(0);
      contentPages->setCurrentWidget(searchResults);
    } else {
      contentPages->setCurrentWidget(emptyResults);
    }
  });
  const auto openResult = [=, &dialog](QListWidgetItem* result) {
    if (!result || contentPages->currentWidget() != searchResults) return;
    const auto match = settingMatches.at(result->data(Qt::UserRole).toInt());
    search->clear();
    categories->setCurrentRow(match.category);
    if (match.formatTab >= 0)
      pages->setCurrentIndex(match.formatTab);
    if (!match.row) {
      categories->setFocus();
      return;
    }
    QTimer::singleShot(0, &dialog, [row = match.row] {
      for (auto* parent = row->parentWidget(); parent; parent = parent->parentWidget()) {
        if (auto* scroll = qobject_cast<QScrollArea*>(parent)) {
          scroll->ensureWidgetVisible(row, 0, 12);
          break;
        }
      }
      if (row->focusProxy() && row->focusProxy()->isEnabled())
        row->setFocus(Qt::TabFocusReason);
    });
  };
  QObject::connect(searchResults, &QListWidget::itemClicked, &dialog, openResult);
  QObject::connect(searchResults, &QListWidget::itemActivated, &dialog, openResult);
  QObject::connect(search, &QLineEdit::returnPressed, &dialog, [=] { openResult(searchResults->currentItem()); });
  auto *settingsFind = new QShortcut(QKeySequence::Find, &dialog);
  QObject::connect(settingsFind, &QShortcut::activated, &dialog, [search] {
    search->setFocus();
    search->selectAll();
  });

  auto setStyle = [controls](const sc::FormatStyle &style) {
    for (const auto &line :
         QString::fromStdString(sc::dumpFormatStyle(style)).split('\n')) {
      auto *c = controls.value(line.section(':', 0, 0));
      if (!c)
        continue;
      auto v = line.section(':', 1).trimmed();
      if (auto *check = qobject_cast<QCheckBox *>(c))
        check->setChecked(v == "true");
      else if (auto *spin = qobject_cast<QSpinBox *>(c))
        spin->setValue(v.toInt());
      else {
        auto *combo = qobject_cast<QComboBox *>(c);
        combo->setCurrentIndex(combo->findData(v));
      }
    }
  };
  auto getStyle = [controls] {
    QString config;
    for (auto it = controls.begin(); it != controls.end(); ++it) {
      auto *c = it.value();
      QString v;
      if (auto *check = qobject_cast<QCheckBox *>(c))
        v = check->isChecked() ? "true" : "false";
      else if (auto *spin = qobject_cast<QSpinBox *>(c))
        v = QString::number(spin->value());
      else
        v = qobject_cast<QComboBox *>(c)->currentData().toString();
      config += it.key() + ": " + v + "\n";
    }
    return sc::parseFormatStyle(config.toStdString());
  };
  try {
    setStyle(settings.formatting);
  } catch (const std::exception &error) {
    setStyle({});
    status->setText(QString::fromUtf8(error.what()));
  }
  state.debounce.setSingleShot(true);
  state.debounce.setInterval(200);
  const auto refresh = [&state, settingsPages, formatting] {
    state.debounce.stop();
    ++state.generation;
    if (state.cancel)
      state.cancel->store(true);
    if (state.profiles && settingsPages->currentWidget() == formatting)
      state.debounce.start();
  };
  QObject::connect(settingsPages, &QStackedWidget::currentChanged, &dialog, refresh);
  QObject::connect(&state.debounce, &QTimer::timeout, &dialog,
                   [&state, &dialog, getStyle, previewSource, preview, status] {
    try {
      auto style = getStyle();
      preview->setDialect(state.dialect);
      if (!formatSlots.tryAcquire()) {
        state.debounce.start();
        return;
      }
      auto *task = new FormatTask;
      task->dialect = state.dialect;
      task->style = style;
      task->source = previewSource->currentIndex() == 0
                         ? (state.sample ? state.sample() : QString{}).left(12000)
                         : example(state.dialect, previewSource->currentIndex());
      if (task->source.trimmed().isEmpty())
        task->source = "select a,b from items where a=1 and b>2;";
      state.cancel = task->cancel;
      const auto current = state.generation;
      QObject::connect(
          task, &FormatTask::completed, &dialog,
          [&state, preview, status, current, style](const sc::FormatResult &r) {
            if (current != state.generation)
              return;
            if (r.ok()) {
              preview->setFormatStyle(style);
              preview->setSourceSql(QString::fromStdString(r.sql));
              status->setText("预览已更新");
            } else
              status->setText(resultError(r));
          },
          Qt::QueuedConnection);
      pool().start(task);
    } catch (const std::exception &e) {
      status->setText(QString::fromUtf8(e.what()));
    }
  });
  QObject::connect(previewSource,
                   qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
                   refresh);
  for (auto *c : controls) {
    if (auto *check = qobject_cast<QCheckBox *>(c))
      QObject::connect(check, &QCheckBox::toggled, &dialog, refresh);
    else if (auto *spin = qobject_cast<QSpinBox *>(c))
      QObject::connect(spin, qOverload<int>(&QSpinBox::valueChanged), &dialog,
                       refresh);
    else
      QObject::connect(qobject_cast<QComboBox *>(c),
                       &QComboBox::currentTextChanged, &dialog, refresh);
  }
  QObject::connect(reset, &QToolButton::clicked, &dialog, [setStyle, preset, refresh] {
    setStyle(sc::formatPreset(preset->currentData().toString().toStdString()));
    refresh();
  });
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [=, &state, &dialog] {
    try {
      auto settings = state.settings;
      auto directory = QDir::fromNativeSeparators(exportDirectory->text().trimmed());
      if (directory.startsWith("~/"))
        directory = QDir::home().filePath(directory.mid(2));
      if (!directory.isEmpty()) {
        const QFileInfo info(directory);
        if (!info.isAbsolute() || (!info.isDir() && directory != settings.exportDirectory))
          throw std::runtime_error("请选择一个现有的保存目录，或恢复为系统默认目录。");
        directory = QDir::cleanPath(directory);
      }
      settings.exportDirectory = directory;
      settings.restoreWorkspace = restore->isChecked();
      settings.workspaceTabs = {Insertion(insertion->currentData().toInt()),
                                newButtonPosition->currentIndex() == 1, compactTabs->isChecked(),
                                foldTabs->isChecked(), editedTabs->isChecked(), hoverClose->isChecked()};
      settings.automaticUpdateCheck = updates->isChecked();
      settings.editorFontFamily = family->currentData().toString();
      settings.editorFontSize = font->value();
      settings.editorIndentWidth = indent->value();
      settings.editorWordWrap = wrap->isChecked();
      settings.editorCompletion = completion->isChecked();
      settings.completionMinPrefix = prefix->value();
      settings.queryRowLimit = rowLimit->currentData().toInt();
      settings.queryStatementLimit = queryStatements->value();
      settings.sqlFileStatementLimit = fileStatements->value();
      settings.resultsBeside = resultLayout->currentIndex() == 1;
      settings.autoMetadata = autoMetadata->isChecked();
      settings.sshDefaults = {sshKeepAlive->value(), sshConnect->value(), sshOperation->value(), sshCompression->isChecked()};
      settings.sshCursorStyle = SshCursorStyle(sshCursor->currentData().toInt());
      settings.sshCursorBlink = sshBlink->isChecked();
      settings.objectNavigation = {showSystemObjects->isChecked(), showColumns->isChecked(),
                                   showCounts->isChecked(), showComments->isChecked(), prefetchCounts->isChecked()};
      settings.databaseConsole = {consoleInputFont->value(), consoleOutputFont->value(),
                                  consoleInputLines->value(), consoleResultRows->value(),
                                  consoleRetainedLines->value()};
      settings.querySafety = {safetyEnabled->isChecked(), safetyConfirm->isChecked(),
          safetyWarnings->isChecked(), safetyBeforeRun->isChecked(), safetyWhileEditing->isChecked(),
          safetyUnmeasured->isChecked(), safetyRows->value(), safetyPercent->value(), safetyTimeout->value()};
      settings.optimizerAssumedRows = assumed->value();
      settings.optimizerMemoryMiB = operatorMemory->value();
      settings.optimizerTimeMs = planningTime->value();
      settings.optimizerGroups = groups->value();
      settings.optimizerMemoMiB = memoMemory->value();
      settings.optimizerCpuWeight = cpuWeight->value();
      settings.optimizerIoWeight = ioWeight->value();
      settings.optimizerMemoryWeight = memoryWeight->value();
      settings.optimizerFilterPushdown = filterRule->isChecked();
      settings.optimizerJoinCommute = commuteRule->isChecked();
      settings.optimizerJoinAssociate = associateRule->isChecked();
      settings.optimizerHep = hepRule->isChecked();
      settings.formatting = getStyle();
      if (state.aiVisited && !state.saveAi()) {
        categories->setCurrentRow(aiSettingsCategory);
        if (auto *feedback = state.aiPage->findChild<QLabel *>("aiModelFeedback"))
          aiScroll->ensureWidgetVisible(feedback);
        return;
      }
      if (state.mcpVisited && !state.saveMcp()) {
        categories->setCurrentRow(mcpSettingsCategory);
        return;
      }
      saveApplicationSettings(state.path, settings);
      state.settings = settings;
      QSettings().setValue("debugger/keymap", debugKeymap->currentIndex());
      if (state.replayGuide)
        QSettings().setValue("debugger/replayGuide", true);
      dialog.accept();
    } catch (const std::exception &e) {
      quesail::ui::MessageDialog::warning(&dialog, "设置未保存", QString::fromUtf8(e.what()));
    }
  });
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  // The stable pages only need their current values restored after a cancelled edit.
  QList<QWidget *> generalControls;
  for (int i = 0; i < aiSettingsCategory; ++i)
    generalControls += settingsPages->widget(i)->findChildren<QWidget *>();
  const auto snapshot = [generalControls, exportDirectory] {
    QVector<std::function<void()>> restore;
    restore.append([exportDirectory, value = exportDirectory->text()] { exportDirectory->setText(value); });
    for (auto *control : generalControls) {
      if (auto *check = qobject_cast<QCheckBox *>(control))
        restore.append([check, value = check->isChecked()] { check->setChecked(value); });
      else if (auto *select = qobject_cast<QComboBox *>(control))
        restore.append([select, value = select->currentIndex()] { select->setCurrentIndex(value); });
      else if (auto *number = qobject_cast<QSpinBox *>(control))
        restore.append([number, value = number->value()] { number->setValue(value); });
      else if (auto *number = qobject_cast<QDoubleSpinBox *>(control))
        restore.append([number, value = number->value()] { number->setValue(value); });
    }
    return restore;
  };
  auto savedControls = snapshot();
  state.prepare = [=, &state](int category) {
    state.replayGuide = false;
    replayDebugGuide->setText("下次打开调试时重播三步引导");
    previewSource->setCurrentIndex(state.sample ? 0 : 1);
    const int index = qBound(0, category, settingsPages->count() - 1);
    const QSignalBlocker searchBlocker(search);
    const QSignalBlocker categoryBlocker(categories);
    search->clear();
    categories->setCurrentRow(index);
    showCategory(index);
    refresh();
  };
  state.afterClose = [&state, &dialog, snapshot, savedControls = std::move(savedControls)]() mutable {
    if (dialog.result() == QDialog::Accepted)
      savedControls = snapshot();
    else
      for (const auto &restore : savedControls) restore();
    if (state.aiVisited)
      endAiModelsSession(state.aiPage);
    state.debounce.stop();
    ++state.generation;
    if (state.cancel) state.cancel->store(true);
  };
}

ApplicationSettingsEditor::~ApplicationSettingsEditor() = default;

const ApplicationSettings &ApplicationSettingsEditor::settings() const {
  return state_->settings;
}

bool ApplicationSettingsEditor::open(sc::Dialect dialect, std::function<QString()> sample, int category,
    const QVector<quesail::ConnectionProfile> &profiles, const QString &connection, const QString &database) {
  auto &state = *state_;
  if (state.dialog.isVisible())
    return false;
  state.profiles = &profiles;
  state.connection = connection;
  state.database = database;
  state.dialect = dialect;
  state.sample = std::move(sample);
  state.aiVisited = state.mcpVisited = false;
  state.prepare(category);
  const bool accepted = state.dialog.exec() == QDialog::Accepted;
  state.profiles = nullptr;
  state.sample = {};
  state.afterClose();
  return accepted;
}

bool editApplicationSettings(QWidget *parent, const QString &path, sc::Dialect dialect, const QString &sample,
    int category, QHash<QString, quesail::AiProfileSecrets> *secrets, AgentMcpRuntime *runtime,
    const QVector<quesail::ConnectionProfile> &profiles, const QString &connection, const QString &database) {
  ApplicationSettings settings;
  try {
    settings = loadApplicationSettings(path);
  } catch (const std::exception &error) {
    quesail::ui::MessageDialog::warning(parent, "无法读取设置", QString::fromUtf8(error.what()));
    return false;
  }
  ApplicationSettingsEditor editor(parent, path, settings, secrets, runtime);
  std::function<QString()> sampleSource;
  if (!sample.trimmed().isEmpty()) sampleSource = [sample] { return sample; };
  return editor.open(dialect, std::move(sampleSource), category, profiles, connection, database);
}
#include "sql_formatting.moc"
