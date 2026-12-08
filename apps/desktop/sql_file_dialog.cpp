#include "main_window.hpp"

#include "database_action_form.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_snippet_controller.hpp"
#include "task_center.hpp"
#include "quesail/sql_file_task.hpp"

#include <QFileDialog>
#include <QFileInfo>
#include <QListWidget>
#include <QLocale>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QTextCursor>

#include <algorithm>

namespace {
using namespace quesail;
using namespace quesail::ui;
using Icon = QuickActionIcon;

QString selectedName(const QComboBox& combo) {
    if (combo.currentIndex() >= 0 && combo.currentText() == combo.itemText(combo.currentIndex()))
        return combo.currentData().toString();
    return combo.currentText().trimmed();
}

void fillNames(Select& combo, const QString& placeholder, QStringList names, const QString& selected,
               bool showSelected) {
    const QSignalBlocker block(&combo);
    combo.clear();
    combo.addItem(placeholder, QString{});
    if (showSelected) names << selected;
    names.removeAll(QString{});
    names.removeDuplicates();
    names.sort(Qt::CaseInsensitive);
    for (const auto& name : names) combo.addItem(name, name);
    if (!showSelected && !selected.isEmpty()) {
        combo.setCurrentIndex(-1);
        combo.setEditText(selected);
    } else {
        combo.setCurrentIndex(qMax(0, combo.findData(selected)));
    }
}

bool canSelectDatabase(DatabaseKind driver) {
    return !isFileDatabase(driver) && !usesSchemaAtConnection(driver) && !isManualJdbc(driver) &&
           driver != DatabaseKind::Firebird && driver != DatabaseKind::IoTDb;
}

bool canSelectSchema(const ConnectionProfile& profile) {
    const auto driver = profile.driver;
    return !profile.http.enabled && !isInterSystems(driver) && !isSpanner(driver) &&
        (usesPostgresCompatibleSql(driver) || usesSchemaAtConnection(driver) || isTrinoFamily(driver) || driver == DatabaseKind::DuckDb);
}

PushButton* iconButton(const QString& label, const char* name, Icon icon, QWidget* parent) {
    auto* button = new PushButton(label, parent);
    button->setObjectName(name);
    button->setIcon(quickActionIcon(icon, false));
    return button;
}

class SqlFileProgressDialog final : public Dialog {
public:
    SqlFileProgressDialog(QWidget* owner, const QString& scope, const QStringList& files)
        : Dialog(owner) {
        namespace appearance = databaseActionForm;
        setObjectName("sqlFileProgressDialog");
        setWindowTitle("执行 SQL 文件");
        setWindowModality(Qt::NonModal);
        setProperty("databaseAction", true);
        auto* layout = appearance::layout(*this, "执行进度", scope, "terminal");
        auto* result = appearance::panel(layout, "databaseActionPanel", 1);
        progress_ = new QProgressBar(this);
        progress_->setObjectName("sqlFileTaskProgress");
        result->addWidget(progress_);
        detail_ = new QPlainTextEdit(this);
        detail_->setObjectName("sqlFileTaskDetails");
        detail_->setReadOnly(true);
        detail_->setPlainText(files.join('\n'));
        result->addWidget(detail_, 1);

        auto* footer = new QHBoxLayout;
        back = iconButton("上一步", "backToSqlTaskFiles", Icon::Previous, this);
        back->setToolTip("返回文件选择，已提交的任务继续执行");
        footer->addWidget(back);
        status_ = appearance::message({});
        footer->addWidget(status_, 1);
        error_ = appearance::message({}, "databaseActionWarningText");
        error_->hide();
        footer->addWidget(error_, 1);
        stop = iconButton("停止执行", "stopSqlFileTask", Icon::Stop, this);
        close_ = iconButton("后台运行", "hideSqlFileTask", Icon::Close, this);
        footer->addWidget(stop);
        footer->addWidget(close_);
        layout->addLayout(footer);
        connect(close_, &QPushButton::clicked, this, &QDialog::close);
    }

    void update(const TaskInfo& task) {
        const auto& current = task.progress;
        const bool active = task.active();
        const bool known = current.total > 0;
        progress_->setRange(0, !known && active ? 0 : 100);
        if (!active || known)
            progress_->setValue(task.state == TaskState::Succeeded ? 100 :
                known ? int(std::clamp(qint64(100) * current.done / current.total, qint64(0), qint64(100))) : 0);
        stop->setEnabled(active && task.state != TaskState::Cancelling);
        if (active) {
            status_->setText(task.state == TaskState::Cancelling ? "正在停止…" : current.phase.isEmpty() ? "等待执行" : current.phase);
            return;
        }
        stop->hide();
        close_->setText("关闭");
        status_->setText(task.state == TaskState::Succeeded ? "执行完成" : "已停止");
        status_->setVisible(task.state != TaskState::Failed);
        error_->setText("执行失败");
        error_->setVisible(task.state == TaskState::Failed);
        detail_->setPlainText(task.detail);
        if (!task.error.isEmpty()) {
            QTextCursor error(detail_->document());
            error.movePosition(QTextCursor::End);
            if (!task.detail.isEmpty()) error.insertText("\n\n");
            QTextCharFormat format;
            format.setForeground(QColor("#8d3331"));
            error.insertText(task.error, format);
        }
        detail_->moveCursor(QTextCursor::Start);
    }

    PushButton* back;
    PushButton* stop;

private:
    QProgressBar* progress_;
    QPlainTextEdit* detail_;
    QLabel* status_;
    QLabel* error_;
    PushButton* close_;
};
}

void MainWindow::runDatabaseSqlFile(const QString& id, const quesail::CatalogNode& node) {
    namespace appearance = quesail::ui::databaseActionForm;
    auto* dialog = new Dialog(this);
    dialog->setObjectName("sqlFileTaskDialog");
    dialog->setProperty("databaseAction", true);
    dialog->setWindowTitle("执行 SQL 文件");
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(790, 635);
    auto* layout = appearance::layout(*dialog, "执行 SQL 文件", {}, "file-code");

    auto* filePanel = appearance::panel(layout, "databaseActionPanel", 1);
    auto* fileHeader = new QHBoxLayout;
    fileHeader->addWidget(connectionForm::iconHeading("folder-open", "SQL 文件", "databaseActionSection"), 1);
    auto* browse = iconButton("添加文件", "browseSqlTaskFiles", Icon::Open, dialog);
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

    auto* targetPanel = appearance::panel(layout);
    targetPanel->addWidget(connectionForm::iconHeading("database", "执行目标", "databaseActionSection"));
    auto* targets = new QHBoxLayout;
    targets->setSpacing(12);
    const auto selector = [&](const char* caption, const char* name) {
        auto* field = new QWidget(dialog);
        auto* column = new QVBoxLayout(field);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(4);
        auto* combo = new Select(field);
        combo->setObjectName(name);
        combo->setAccessibleName(caption);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        column->addWidget(new QLabel(caption, field));
        column->addWidget(combo);
        targets->addWidget(field, 1);
        return combo;
    };
    auto* connection = selector("连接", "sqlTaskConnection");
    auto* database = selector("数据库", "sqlTaskDatabase");
    auto* schema = selector("Schema", "sqlTaskSchema");
    for (auto* combo : {database, schema}) {
        combo->setEditable(true);
        combo->setInsertPolicy(QComboBox::NoInsert);
    }
    targetPanel->addLayout(targets);
    auto* schemaHint = appearance::message({});
    targetPanel->addWidget(schemaHint);
    for (const auto& profile : profiles_)
        if (supportsSqlFileTasks(profile.driver))
            connection->addItem(connectionListIcon(profile.driver), profile.name, profile.id);

    auto* options = appearance::panel(layout);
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

    auto* footer = new QHBoxLayout;
    auto* status = appearance::message({}, "databaseActionWarningText");
    footer->addWidget(status, 1);
    auto* close = iconButton("关闭", "closeSqlFileSetup", Icon::Close, dialog);
    auto* run = iconButton("执行", "executeSqlFiles", Icon::Run, dialog);
    run->setIcon(quickActionIcon(Icon::Run, false, Qt::white));
    run->setDefault(true);
    footer->addWidget(close);
    footer->addWidget(run);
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
        const bool enabled = canSelectSchema(*profile);
        schema->parentWidget()->setVisible(enabled);
        if (enabled) {
            const auto selected = canSelectDatabase(profile->driver) ? selectedName(*database) : QString{};
            const auto targetDb = selected.isEmpty() ? profile->database : selected;
            const bool schemasBelongToConnection = usesSchemaAtConnection(profile->driver) || profile->driver == DatabaseKind::DuckDb;
            QStringList names;
            for (const auto& catalog : navigation_->namespaces(profile->id))
                if (catalog.kind == "schema" && (catalog.database == targetDb || schemasBelongToConnection))
                    names << catalog.schema;
            fillNames(*schema, "默认 Schema", names, preferred, showNamespaceChoice(
                profile->driver, {"schema", preferred, schemasBelongToConnection ? QString{} : targetDb, preferred}));
        }
        const bool needsQualifier = !enabled && !preferred.isEmpty() && profile->driver != DatabaseKind::SQLite &&
                                    !isMySqlFamily(profile->driver);
        schemaHint->setText(needsQualifier ? QString("此连接使用默认 Schema，访问 %1 请在 SQL 中限定对象名。")
                                               .arg(preferred) : QString{});
        schemaHint->setVisible(needsQualifier);
    };
    const auto loadTarget = [this, selectedProfile, database, loadSchemas, updateOptions](const CatalogNode& initial) {
        const auto profile = selectedProfile();
        if (!profile) return;
        const bool chooseDatabase = canSelectDatabase(profile->driver);
        database->parentWidget()->setVisible(chooseDatabase);
        if (chooseDatabase) {
            auto names = queryDatabases_.value(profile->id);
            names << profile->database;
            for (const auto& catalog : navigation_->namespaces(profile->id))
                if (catalog.kind == "database") names << catalog.database;
            const auto suggested = initial.database.isEmpty() ? profile->database : initial.database;
            const auto showDatabase = [&](const QString& name) {
                return showNamespaceChoice(profile->driver, {"database", name, name});
            };
            names.erase(std::remove_if(names.begin(), names.end(),
                                       [&](const auto& name) { return !showDatabase(name); }), names.end());
            fillNames(*database, "连接默认数据库", names, suggested, showDatabase(suggested));
        }
        const auto preferredSchema = isMySqlFamily(profile->driver) || profile->driver == DatabaseKind::SQLite ? QString{} : initial.schema;
        loadSchemas(preferredSchema);
        updateOptions();
    };

    connect(browse, &QPushButton::clicked, dialog, [=] {
        auto* picker = new QFileDialog(dialog, "选择 SQL 文件");
        picker->setObjectName("sqlTaskFilePicker");
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setFileMode(QFileDialog::ExistingFiles);
        picker->setNameFilters({"SQL 文件 (*.sql)", "所有文件 (*)"});
        browse->setEnabled(false);
        connect(picker, &QFileDialog::finished, browse, [browse] { browse->setEnabled(true); });
        connect(picker, &QFileDialog::filesSelected, dialog, [=](const QStringList& paths) {
            status->clear();
            QSet<QString> present;
            for (int index = 0; index < files->count(); ++index)
                present.insert(files->item(index)->data(Qt::UserRole).toString());
            for (const auto& path : paths) {
                if (present.contains(path)) continue;
                if (files->count() == maxSqlTaskFiles) {
                    status->setText(QString("一次最多执行 %1 个文件").arg(maxSqlTaskFiles));
                    break;
                }
                const QFileInfo file(path);
                const auto size = QLocale().formattedDataSize(file.size());
                auto* item = new QListWidgetItem(quickActionIcon(Icon::Query, false), QString("%1 · %2").arg(file.fileName(), size));
                item->setData(Qt::UserRole, path);
                item->setToolTip("<qt>" + path.toHtmlEscaped() + "<br>" + size.toHtmlEscaped() + "</qt>");
                files->addItem(item);
                present.insert(path);
            }
        });
        picker->QDialog::open();
    });
    connect(remove, &QPushButton::clicked, dialog, [=] {
        qDeleteAll(files->selectedItems());
        status->clear();
    });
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

    const auto openProgressWindows = std::make_shared<int>(0);
    auto* owner = this;
    connect(run, &QPushButton::clicked, dialog, [=] {
        const auto selected = selectedProfile();
        if (!selected || !files->count()) return;
        CatalogNode target;
        if (canSelectDatabase(selected->driver)) target.database = selectedName(*database);
        if (canSelectSchema(*selected)) target.schema = selectedName(*schema);
        const auto key = selected->id;
        const auto databaseName = target.database.isEmpty() ? selected->database : target.database;
        const auto databaseLabel = isFileDatabase(selected->driver) ? QFileInfo(databaseName).fileName() : databaseName;
        const auto scope = QStringList{selected->name, databaseLabel, target.schema}.filter(QRegularExpression(".+")).join(" / ");
        if (MessageDialog::question(dialog, "确认执行 SQL 文件",
                QString("将在 %1 执行 %2 个 SQL 文件。SQL 可能修改或删除数据。").arg(scope).arg(files->count()),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        const auto profile = owner->databaseToolProfile(key, target);
        if (!profile) return;
        SqlFileTask request;
        for (int index = 0; index < files->count(); ++index)
            request.files << files->item(index)->data(Qt::UserRole).toString();
        request.schema = target.schema;
        request.statementLimit = owner->preferences_.sqlFileStatementLimit;
        if (encoding->currentData().isValid()) request.encoding = ScriptEncoding(encoding->currentData().toInt());
        request.transaction = transaction->isEnabled() && transaction->isChecked();
        request.continueOnError = continueOnError->isEnabled() && continueOnError->isChecked();
        request.disableForeignKeys = disableForeignKeys->isEnabled() && disableForeignKeys->isChecked();
        if (expand->isChecked()) {
            const auto store = quesail::localStorePath(owner->dataDirectory_);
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
        const auto taskId = owner->tasks_->submit({"执行 SQL 文件", scope, resource, {}}, [profile = *profile, request](const TaskContext& task) {
            return executeSqlFileTask(profile, request, task);
        }, &rejection);
        if (taskId.isEmpty()) { status->setText(rejection); return; }

        auto* progress = new SqlFileProgressDialog(owner, scope, request.files);
        progress->setGeometry(dialog->geometry());
        const bool autoHide = autoClose->isChecked();
        ++*openProgressWindows;
        dialog->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(progress, &QObject::destroyed, dialog, [dialog, openProgressWindows] {
            if (--*openProgressWindows) return;
            if (dialog->isVisible()) dialog->setAttribute(Qt::WA_DeleteOnClose);
            else dialog->deleteLater();
        });
        connect(progress->back, &QPushButton::clicked, dialog, [dialog, progress, browse] {
            dialog->move(progress->pos());
            progress->hide();
            dialog->show();
            dialog->raise();
            dialog->activateWindow();
            browse->setFocus();
        });
        connect(progress->stop, &QPushButton::clicked, progress, [owner, taskId] { owner->tasks_->cancel(taskId); });
        connect(owner->tasks_, &BackgroundTasks::changed, progress, [owner, progress, taskId, autoHide](const QString& changed) {
            if (changed != taskId) return;
            if (const auto* task = owner->tasks_->info(taskId)) {
                progress->update(*task);
                if (autoHide && task->state == TaskState::Succeeded) progress->hide();
            }
        });
        connect(owner->tasks_, &BackgroundTasks::finished, progress,
                [owner, taskId, key, databaseName = profile->database](const QString& finished, const TaskResult& result) {
            if (finished == taskId && result.payload.toBool()) owner->metadata_->invalidate(key, databaseName);
        });
        progress->update(*owner->tasks_->info(taskId));
        owner->taskCenter_->rememberDialog(taskId, *progress, true);
        status->clear();
        dialog->hide();
        progress->show();
    });
    dialog->show();
    browse->setFocus();
}
