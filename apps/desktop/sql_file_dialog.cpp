#include "main_window.hpp"

#include "database_action_form.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_snippet_controller.hpp"
#include "task_center.hpp"
#include "navidog/sql_file_task.hpp"

#include <QFileDialog>
#include <QFileInfo>
#include <QListWidget>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSignalBlocker>

#include <algorithm>

namespace {
using namespace navidog;
using namespace navidog::ui;
using Icon = QuickActionIcon;

QString selectedName(const QComboBox& combo) {
    if (combo.currentIndex() >= 0 && combo.currentText() == combo.itemText(combo.currentIndex()))
        return combo.currentData().toString();
    return combo.currentText().trimmed();
}

void fillNames(Select& combo, const QString& placeholder, QStringList names, const QString& selected) {
    const QSignalBlocker block(&combo);
    combo.clear();
    combo.addItem(placeholder, QString{});
    if (!selected.isEmpty()) names << selected;
    names.removeAll(QString{});
    names.removeDuplicates();
    names.sort(Qt::CaseInsensitive);
    for (const auto& name : names) combo.addItem(name, name);
    combo.setCurrentIndex(qMax(0, combo.findData(selected)));
}

bool canSetSchema(const ConnectionProfile& profile) {
    const auto driver = profile.driver;
    return !profile.http.enabled && !isInterSystems(driver) && !isSpanner(driver) && driver != DatabaseKind::BigQuery &&
        (usesPostgresCompatibleSql(driver) || usesSchemaAtConnection(driver) || isTrinoFamily(driver) || driver == DatabaseKind::DuckDb);
}

PushButton* iconButton(const QString& label, const char* name, Icon icon, QWidget* parent) {
    auto* button = new PushButton(label, parent);
    button->setObjectName(name);
    button->setIcon(quickActionIcon(icon, false));
    return button;
}
}

void MainWindow::runDatabaseSqlFile(const QString& id, const navidog::CatalogNode& node) {
    namespace appearance = navidog::ui::databaseActionForm;
    auto* dialog = new Dialog(this);
    dialog->setObjectName("sqlFileTaskDialog");
    dialog->setProperty("databaseAction", true);
    dialog->setWindowTitle("执行 SQL 文件");
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(790, 635);
    auto* layout = appearance::layout(*dialog, "执行 SQL 文件", {}, "file-code");
    auto* config = new QWidget(dialog);
    auto* form = new QVBoxLayout(config);
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(11);
    layout->addWidget(config);

    auto* filePanel = appearance::panel(form);
    auto* fileHeader = new QHBoxLayout;
    fileHeader->addWidget(connectionForm::iconHeading("folder-open", "SQL 文件", "databaseActionSection"), 1);
    auto* browse = iconButton("添加文件…", "browseSqlTaskFiles", Icon::Open, dialog);
    auto* remove = iconButton("移除", "removeSqlTaskFile", Icon::Remove, dialog);
    fileHeader->addWidget(remove);
    fileHeader->addWidget(browse);
    filePanel->addLayout(fileHeader);
    auto* files = new QListWidget(dialog);
    files->setObjectName("sqlTaskFiles");
    files->setAccessibleName("待执行的 SQL 文件");
    files->setSelectionMode(QAbstractItemView::ExtendedSelection);
    files->setDragDropMode(QAbstractItemView::InternalMove);
    files->setTextElideMode(Qt::ElideMiddle);
    files->setMinimumHeight(76);
    files->setMaximumHeight(110);
    filePanel->addWidget(files);
    auto* encodingRow = new QHBoxLayout;
    encodingRow->addWidget(new QLabel("文件编码", dialog));
    auto* encoding = new Select(dialog);
    encoding->setObjectName("sqlTaskEncoding");
    encoding->setToolTip("有 BOM 时优先用 BOM 指定的编码。自动检测其余文件时使用 UTF-8。");
    encoding->addItem("自动检测");
    encoding->addItem("UTF-8", int(ScriptEncoding::Utf8));
    encoding->addItem("UTF-16 LE", int(ScriptEncoding::Utf16LE));
    encoding->addItem("UTF-16 BE", int(ScriptEncoding::Utf16BE));
    encoding->addItem("GB18030", int(ScriptEncoding::Gb18030));
    encodingRow->addWidget(encoding);
    auto* fileCaption = appearance::message("按列表顺序执行 · 单文件上限 16 MiB");
    encodingRow->addWidget(fileCaption, 1);
    filePanel->addLayout(encodingRow);

    auto* targetPanel = appearance::panel(form);
    targetPanel->addWidget(connectionForm::iconHeading("database", "执行目标", "databaseActionSection"));
    auto* targetGrid = new QGridLayout;
    targetGrid->setHorizontalSpacing(12);
    const auto selector = [&](int index, const char* caption, const char* name) {
        auto* combo = new Select(dialog);
        combo->setObjectName(name);
        combo->setAccessibleName(caption);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        targetGrid->addWidget(new QLabel(caption, dialog), 0, index);
        targetGrid->addWidget(combo, 1, index);
        targetGrid->setColumnStretch(index, 1);
        return combo;
    };
    auto* connection = selector(0, "连接", "sqlTaskConnection");
    auto* database = selector(1, "数据库", "sqlTaskDatabase");
    auto* schema = selector(2, "Schema", "sqlTaskSchema");
    for (auto* combo : {database, schema}) {
        combo->setEditable(true);
        combo->setInsertPolicy(QComboBox::NoInsert);
    }
    targetPanel->addLayout(targetGrid);
    auto* schemaHint = appearance::message({});
    targetPanel->addWidget(schemaHint);
    for (const auto& profile : profiles_)
        if (supportsSqlFileTasks(profile.driver))
            connection->addItem(connectionListIcon(profile.driver), profile.name, profile.id);

    auto* options = appearance::panel(form);
    options->addWidget(connectionForm::iconHeading("sliders-horizontal", "执行选项", "databaseActionSection"));
    auto* optionGrid = new QGridLayout;
    const auto option = [&](const char* caption, const char* name, int index) {
        auto* box = new CheckBox(caption, dialog);
        box->setObjectName(name);
        optionGrid->addWidget(box, index / 2, index % 2);
        return box;
    };
    auto* transaction = option("使用事务", "sqlTaskTransaction", 0);
    transaction->setToolTip("出错或取消时回滚当前事务。数据库的隐式提交规则仍然生效。");
    auto* continueOnError = option("出错后继续", "sqlTaskContinue", 1);
    auto* expand = option("展开查询与片段引用", "sqlTaskReferences", 2);
    expand->setToolTip("展开当前数据库查询库中的 {{query: 名称}} 和 {{snippet: 名称}}。");
    auto* disableForeignKeys = option("临时关闭外键检查", "sqlTaskForeignKeys", 3);
    disableForeignKeys->setToolTip("仅对本次执行使用的独立会话生效。");
    auto* autoClose = option("成功后收起窗口", "sqlTaskAutoClose", 4);
    options->addLayout(optionGrid);

    auto* execution = new QFrame(dialog);
    execution->setObjectName("databaseActionPanel");
    auto* resultPanel = new QVBoxLayout(execution);
    resultPanel->setContentsMargins(14, 12, 14, 12);
    resultPanel->addWidget(connectionForm::iconHeading("terminal", "执行进度", "databaseActionSection"));
    auto* targetLabel = appearance::message({});
    resultPanel->addWidget(targetLabel);
    auto* progress = new QProgressBar(execution);
    progress->setObjectName("sqlFileTaskProgress");
    resultPanel->addWidget(progress);
    auto* detail = new QPlainTextEdit(execution);
    detail->setObjectName("sqlFileTaskDetails");
    detail->setReadOnly(true);
    resultPanel->addWidget(detail, 1);
    layout->addWidget(execution, 1);
    execution->hide();

    auto* footer = new QHBoxLayout;
    auto* status = appearance::message({});
    status->setObjectName("sqlFileTaskStatus");
    footer->addWidget(status, 1);
    auto* stop = iconButton("停止执行", "stopSqlFileTask", Icon::Stop, dialog);
    auto* close = iconButton("关闭", "hideSqlFileTask", Icon::Close, dialog);
    auto* run = iconButton("执行", "executeSqlFiles", Icon::Run, dialog);
    run->setIcon(quickActionIcon(Icon::Run, false, Qt::white));
    run->setDefault(true);
    for (auto* button : {stop, close, run}) footer->addWidget(button);
    stop->hide();
    layout->addLayout(footer);

    const auto selectedProfile = [this, connection]() -> std::optional<ConnectionProfile> {
        const auto key = connection->currentData().toString();
        const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == key; });
        if (found != profiles_.cend()) return *found;
        return {};
    };
    const auto updateOptions = [=] {
        const auto profile = selectedProfile();
        transaction->setEnabled(profile && supportsSqlFileTransaction(*profile));
        disableForeignKeys->setEnabled(profile && supportsSqlFileForeignKeys(*profile));
        continueOnError->setEnabled(!transaction->isEnabled() || !transaction->isChecked());
        run->setEnabled(profile && files->count() > 0);
        remove->setEnabled(!files->selectedItems().isEmpty());
        fileCaption->setText(files->count() ? QString("已选 %1 个文件 · 可拖动调整执行顺序").arg(files->count())
                                          : QString("单文件上限 16 MiB"));
    };
    const auto loadSchemas = [this, selectedProfile, database, schema, schemaHint](const QString& preferred) {
        const auto profile = selectedProfile();
        if (!profile) return;
        const auto targetDb = selectedName(*database);
        const bool schemasBelongToConnection = usesSchemaAtConnection(profile->driver) || profile->driver == DatabaseKind::DuckDb;
        QStringList names;
        for (const auto& catalog : navigation_->namespaces(profile->id))
            if (catalog.kind == "schema" && (catalog.database == targetDb || schemasBelongToConnection))
                names << catalog.schema;
        fillNames(*schema, "默认 Schema", names, preferred);
        const bool enabled = canSetSchema(*profile);
        schema->setEnabled(enabled);
        const bool needsQualifier = !enabled && !preferred.isEmpty() && profile->driver != DatabaseKind::SQLite &&
                                    !isMySqlFamily(profile->driver);
        schemaHint->setText(needsQualifier ? QString("此连接使用默认 Schema，访问 %1 请在 SQL 中限定对象名。")
                                               .arg(preferred) : QString{});
        schemaHint->setVisible(needsQualifier);
    };
    const auto loadTarget = [this, selectedProfile, database, loadSchemas, updateOptions](const CatalogNode& initial) {
        const auto profile = selectedProfile();
        if (!profile) return;
        const bool fileBased = isFileDatabase(profile->driver);
        const bool useDefaultDatabase = fileBased || usesSchemaAtConnection(profile->driver) || isManualJdbc(profile->driver);
        QStringList names;
        if (!useDefaultDatabase) {
            names << profile->database;
            for (const auto& catalog : navigation_->namespaces(profile->id))
                if (catalog.kind == "database") names << catalog.database;
        }
        const auto suggested = useDefaultDatabase ? QString{} : initial.database.isEmpty() ? profile->database : initial.database;
        fillNames(*database, fileBased ? QFileInfo(profile->database).fileName() : QString("连接默认数据库"), names, suggested);
        database->setEnabled(!useDefaultDatabase);
        const auto preferredSchema = isMySqlFamily(profile->driver) || profile->driver == DatabaseKind::SQLite ? QString{} : initial.schema;
        loadSchemas(preferredSchema);
        updateOptions();
    };

    connect(browse, &QPushButton::clicked, dialog, [=] {
        const auto paths = QFileDialog::getOpenFileNames(dialog, "选择 SQL 文件", {}, "SQL 文件 (*.sql);;所有文件 (*)");
        for (const auto& path : paths) {
            if (!files->findItems(path, Qt::MatchExactly).isEmpty()) continue;
            if (files->count() == maxSqlTaskFiles) {
                status->setText(QString("一次最多执行 %1 个文件").arg(maxSqlTaskFiles));
                break;
            }
            auto* item = new QListWidgetItem(quickActionIcon(Icon::Query, false), path, files);
            item->setToolTip("<qt>" + path.toHtmlEscaped() + "</qt>");
        }
    });
    connect(remove, &QPushButton::clicked, dialog, [=] { qDeleteAll(files->selectedItems()); });
    connect(files, &QListWidget::itemSelectionChanged, dialog, updateOptions);
    connect(files->model(), &QAbstractItemModel::rowsInserted, dialog, updateOptions);
    connect(files->model(), &QAbstractItemModel::rowsRemoved, dialog, updateOptions);
    connect(transaction, &QCheckBox::toggled, dialog, updateOptions);
    connect(connection, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, [=] { loadTarget({}); });
    connect(database, QOverload<int>::of(&QComboBox::activated), dialog, [=] { loadSchemas({}); });
    connect(database->lineEdit(), &QLineEdit::editingFinished, dialog, [=] {
        if (database->lineEdit()->isModified()) loadSchemas({});
    });
    connect(close, &QPushButton::clicked, dialog, &QDialog::close);
    connection->setCurrentIndex(connection->findData(id));
    loadTarget(node);
    updateOptions();

    auto taskId = std::make_shared<QString>();
    connect(stop, &QPushButton::clicked, dialog, [this, taskId] { tasks_->cancel(*taskId); });
    auto* owner = this;
    connect(run, &QPushButton::clicked, dialog, [=] {
        CatalogNode target;
        target.database = selectedName(*database);
        target.schema = schema->isEnabled() ? selectedName(*schema) : QString{};
        const auto key = connection->currentData().toString();
        const auto selected = selectedProfile();
        if (!selected || !files->count()) return;
        const auto databaseName = target.database.isEmpty() ? selected->database : target.database;
        const auto databaseLabel = isFileDatabase(selected->driver) ? QFileInfo(databaseName).fileName() : databaseName;
        const auto scope = QStringList{selected->name, databaseLabel, target.schema}.filter(QRegularExpression(".+")).join(" / ");
        if (MessageDialog::question(dialog, "确认执行 SQL 文件",
                QString("将在 %1 执行 %2 个 SQL 文件。SQL 可能修改或删除数据。").arg(scope).arg(files->count()),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        const auto profile = owner->databaseToolProfile(key, target);
        if (!profile) return;
        SqlFileTask request;
        for (int index = 0; index < files->count(); ++index) request.files << files->item(index)->text();
        request.schema = target.schema;
        if (encoding->currentData().isValid()) request.encoding = ScriptEncoding(encoding->currentData().toInt());
        request.transaction = transaction->isEnabled() && transaction->isChecked();
        request.continueOnError = continueOnError->isEnabled() && continueOnError->isChecked();
        request.disableForeignKeys = disableForeignKeys->isEnabled() && disableForeignKeys->isChecked();
        if (expand->isChecked()) {
            const auto store = navidog::localStorePath(owner->dataDirectory_);
            const auto databaseScope = profile->driver == DatabaseKind::SQLite ? QString{} : profile->database;
            request.expandReferences = [store, key, databaseScope](const QString& sql) {
                return expandStoredQuerySnippets(store, key, databaseScope, sql);
            };
        }
        QString resource = key + "/" + profile->database;
        if (isFileDatabase(profile->driver) && !profile->database.isEmpty() && profile->database != ":memory:") {
            const QFileInfo file(profile->database);
            const auto canonicalPath = file.canonicalFilePath();
            resource = canonicalPath.isEmpty() ? file.absoluteFilePath() : canonicalPath;
        }
        QString rejection;
        *taskId = owner->tasks_->submit({"执行 SQL 文件", scope, resource, {}}, [profile = *profile, request](const TaskContext& task) {
            return executeSqlFileTask(profile, request, task);
        }, &rejection);
        if (taskId->isEmpty()) { status->setText(rejection); return; }

        dialog->setAttribute(Qt::WA_DeleteOnClose, false);
        owner->taskCenter_->rememberDialog(*taskId, *dialog, true);
        config->hide();
        execution->show();
        targetLabel->setText(QString("%1\n%2 个文件").arg(scope).arg(request.files.size()));
        detail->setPlainText(request.files.join('\n'));
        run->hide();
        stop->show();
        close->setText("后台运行");
        const auto updateProgress = [=] {
            const auto* task = owner->tasks_->info(*taskId);
            if (!task) return;
            const auto& current = task->progress;
            const bool active = task->active();
            const bool known = current.total > 0;
            progress->setRange(0, !known && active ? 0 : 100);
            if (!active || known)
                progress->setValue(task->state == TaskState::Succeeded ? 100 :
                    known ? int(std::clamp(qint64(100) * current.done / current.total, qint64(0), qint64(100))) : 0);
            stop->setEnabled(active && task->state != TaskState::Cancelling);
            if (active) {
                status->setText(task->state == TaskState::Cancelling ? "正在停止…" : current.phase.isEmpty() ? "等待执行" : current.phase);
                return;
            }
            stop->hide();
            close->setText("关闭");
            status->setText(task->state == TaskState::Succeeded ? "执行完成" : task->state == TaskState::Cancelled ? "已停止" : "执行失败");
            detail->setPlainText(QStringList{task->detail, task->error}.filter(QRegularExpression(".+")).join("\n\n"));
            if (autoClose->isChecked() && task->state == TaskState::Succeeded) dialog->hide();
        };
        connect(owner->tasks_, &BackgroundTasks::changed, dialog, [=](const QString& changed) {
            if (changed == *taskId) updateProgress();
        });
        connect(owner->tasks_, &BackgroundTasks::finished, dialog,
                [owner, taskId, key, databaseName = profile->database](const QString& finished, const TaskResult& result) {
            if (finished == *taskId && result.payload.toBool()) owner->metadata_->invalidate(key, databaseName);
        });
        updateProgress();
    });
    dialog->show();
    browse->setFocus();
}
