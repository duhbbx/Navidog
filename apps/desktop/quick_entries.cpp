#include "main_window.hpp"
#include "mysql_accounts_pane.hpp"
#include "server_accounts_pane.hpp"
#include "query_session_controller.hpp"
#include "export_paths.hpp"
#include "navigation_pane.hpp"
#include "data_pane.hpp"
#include "metadata_controller.hpp"
#include "query_pane.hpp"
#include "mysql_event_dialog.hpp"
#include "scheduled_jobs_dialog.hpp"
#include "navidog/database_tools.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include "message_dialog.hpp"
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTemporaryDir>
#include <cmath>
#include <functional>

namespace {
using navidog::DatabaseKind;
using Icon = navidog::ui::QuickActionIcon;

QDir queryDirectory(const QString& workspace, const QString& id, const QString& database, const QString& schema) {
    const auto scope = QJsonDocument(QJsonArray{id, database, schema}).toJson(QJsonDocument::Compact);
    const auto key = QCryptographicHash::hash(scope, QCryptographicHash::Sha256).toHex();
    return QDir(QDir(workspace).filePath("queries/" + QString::fromLatin1(key)));
}

QString queryFileName(QString name) {
    name = name.trimmed();
    if (name.endsWith(".sql", Qt::CaseInsensitive)) name.chop(4);
    if (name.isEmpty() || name.startsWith('.') || name.size() > 140 ||
        name.contains(QRegularExpression("[\\\\/:*?\"<>|\\x00-\\x1f]")))
        return {};
    return name + ".sql";
}

QString askQueryName(QWidget* parent, const QString& initial = {}) {
    bool accepted = false;
    const auto name = QInputDialog::getText(parent, "查询名称", "名称", QLineEdit::Normal, initial, &accepted);
    if (!accepted || name.trimmed().isEmpty()) return {};
    const auto file = queryFileName(name);
    if (file.isEmpty())
        navidog::ui::MessageDialog::warning(parent, "查询名称无效", "请输入不包含路径或保留字符的名称。");
    return file;
}

class QueryLibrary final : public WorkspacePane {
public:
    QueryLibrary(const QString& id, const QString& db, const QString& schemaName, QDir directory)
        : schema(schemaName), folder(std::move(directory)) {
        profileId = id;
        database = db;
        setObjectName("queryLibrary");
    }
    QJsonObject sessionState() const override {
        return {{"kind", "queryLibrary"}, {"profileId", profileId}, {"database", database}, {"schema", schema}};
    }
    void refresh(const QString& preferred = {}) {
        model->removeRows(0, model->rowCount());
        int selected = 0;
        for (const auto& file : folder.entryInfoList({"*.sql"}, QDir::Files | QDir::NoSymLinks, QDir::Name | QDir::IgnoreCase)) {
            if (!file.fileName().contains(filter->text().trimmed(), Qt::CaseInsensitive)) continue;
            if (file.fileName() == preferred) selected = model->rowCount();
            auto* name = new QStandardItem(file.completeBaseName());
            name->setData(file.fileName(), Qt::UserRole);
            model->appendRow({name, new QStandardItem(file.lastModified().toString("yyyy-MM-dd HH:mm"))});
        }
        if (model->rowCount()) {
            grid->selectRow(selected);
            if (!preferred.isEmpty()) grid->scrollTo(model->index(selected, 0));
        }
        hint->setText(model->rowCount() ? QString("%1 条查询").arg(model->rowCount())
                                       : "没有匹配的查询。可以新建查询语句或导入 SQL 文件。");
    }
    QString selectedName() const { return grid->currentIndex().siblingAtColumn(0).data(Qt::UserRole).toString(); }
    QString schema;
    QDir folder;
    QStandardItemModel* model = nullptr;
    navidog::ui::ObjectGrid* grid = nullptr;
    navidog::ui::TextInput* filter = nullptr;
    QLabel* hint = nullptr;
};

void createLibraryQuery(QueryLibrary& library, const ApplicationSettings& settings,
                        const navidog::ConnectionProfile* profile, navidog::MetadataSnapshotPtr metadata) {
    navidog::ui::Dialog dialog(&library);
    dialog.setObjectName("newLibraryQueryDialog");
    dialog.setWindowTitle("新建查询语句");
    dialog.resize(720, 470);
    auto* layout = new QVBoxLayout(&dialog);
    auto* fields = new QFormLayout;
    auto* name = new navidog::ui::TextInput;
    name->setObjectName("newLibraryQueryName");
    fields->addRow("名称", name);
    layout->addLayout(fields);

    auto* editor = new SqlEditor(&dialog);
    editor->setObjectName("newLibraryQuerySql");
    editor->setAccessibleName("SQL 语句");
    editor->setPlaceholderText("输入 SQL…");
    if (profile) editor->setDatabaseContext(*profile, library.database, library.schema);
    editor->setMetadataSnapshot(std::move(metadata));
    editor->setQuerySafetyPolicy(settings.querySafety);
    editor->applyPreferences(settings.editorFontSize, settings.editorIndentWidth, settings.editorWordWrap,
                             settings.editorCompletion, settings.completionMinPrefix);
    layout->addWidget(editor, 1);

    auto* error = new QLabel;
    error->setObjectName("newLibraryQueryError");
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    auto* buttons = new navidog::ui::FormButtons(&dialog);
    auto* save = buttons->button(QDialogButtonBox::Save);
    save->setEnabled(false);
    layout->addWidget(buttons);
    const auto edited = [=] {
        error->hide();
        save->setEnabled(!name->text().trimmed().isEmpty() && !editor->document()->isEmpty());
    };
    QObject::connect(name, &QLineEdit::textChanged, &dialog, edited);
    QObject::connect(editor, &QPlainTextEdit::textChanged, &dialog, edited);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QString savedName;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto filename = queryFileName(name->text());
        try {
            if (filename.isEmpty()) throw std::runtime_error("请输入不含路径或保留字符的名称（最多 140 个字符）。");
            if (editor->document()->characterCount() - 1 > navidog::defaultScriptBytes)
                throw std::runtime_error("SQL 文本超过 4 MiB");
            const auto sql = editor->toPlainText();
            if (sql.trimmed().isEmpty()) throw std::runtime_error("请输入 SQL 语句。");
            if (!library.folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
            // Publish a complete file without replacing a name created elsewhere during the save.
            QTemporaryDir staging(library.folder.filePath(".new-query-XXXXXX"));
            if (!staging.isValid()) throw std::runtime_error(staging.errorString().toStdString());
            QFile file(staging.filePath("statement.sql"));
            navidog::writeScriptDocument({}, file.fileName(), sql);
            const auto target = library.folder.filePath(filename);
            if (!file.rename(target)) {
                const QFileInfo info(target);
                if (info.exists() || info.isSymLink()) throw std::runtime_error("查询库中已有同名文件");
                throw std::runtime_error(file.errorString().toStdString());
            }
            savedName = filename;
            dialog.accept();
        } catch (const std::exception& e) {
            error->setText(QString::fromUtf8(e.what()));
            error->show();
        }
    });
    name->setFocus();
    if (dialog.exec() != QDialog::Accepted) return;
    if (!savedName.contains(library.filter->text().trimmed(), Qt::CaseInsensitive)) {
        const QSignalBlocker blocker(library.filter);
        library.filter->clear();
    }
    library.refresh(savedName);
}

class ResultChart final : public QWidget {
public:
    explicit ResultChart(navidog::QueryResult result) : values(std::move(result)) { setMinimumSize(520, 310); }
    void setColumns(int category, int metric) { labelColumn = category; valueColumn = metric; update(); }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor("#ffffff"));
        struct Bar { QString label; double value; };
        QVector<Bar> bars;
        double low = 0, high = 0;
        for (const auto& row : values.rows) {
            const auto cell = row.value(valueColumn);
            bool ok = false;
            const auto number = cell.toDouble(&ok);
            if (ok && !cell.isNull() && std::isfinite(number)) {
                const auto label = row.value(labelColumn);
                bars.push_back({label.isNull() ? QString("NULL") : label.toString(), number});
                low = std::min(low, number); high = std::max(high, number);
            }
            if (bars.size() == 24) break;
        }
        painter.setPen(QColor("#344d64"));
        if (bars.isEmpty()) {
            painter.drawText(rect(), Qt::AlignCenter, "所选数值列没有可绘制的数据");
            return;
        }
        const auto left = 158.0, right = double(width() - 78);
        const auto extent = std::max(std::abs(low), std::abs(high));
        const auto scaledLow = extent > 0 ? low / extent : 0.0;
        const auto span = extent > 0 ? high / extent - scaledLow : 1.0;
        const auto position = [&](double value) {
            return left + ((extent > 0 ? value / extent : 0.0) - scaledLow) / span * (right - left);
        };
        const auto zero = position(0);
        const auto step = (height() - 20.0) / bars.size();
        painter.setPen(QPen(QColor("#cbd7e3"), 1));
        painter.drawLine(QLineF(zero, 6, zero, height() - 6));
        for (int i = 0; i < bars.size(); ++i) {
            const auto& bar = bars[i];
            const auto y = 10 + i * step, x = position(bar.value);
            painter.setPen(QColor("#344d64"));
            painter.drawText(QRectF(8, y, 140, step), Qt::AlignRight | Qt::AlignVCenter,
                             fontMetrics().elidedText(bar.label, Qt::ElideRight, 140));
            painter.fillRect(QRectF(std::min(zero, x), y + step * .18, std::max(1.0, std::abs(zero - x)), step * .64),
                             bar.value < 0 ? QColor("#9c5391") : QColor("#167f7a"));
            painter.drawText(QRectF(right + 8, y, 62, step), Qt::AlignRight | Qt::AlignVCenter,
                             QString::number(bar.value, 'g', 6));
        }
    }
private:
    navidog::QueryResult values;
    int labelColumn = 0, valueColumn = 0;
};
}

navidog::CatalogNode MainWindow::quickEntryContext(QString& profileId) const {
    navidog::CatalogNode context;
    if (auto* selected = navigation_->currentItem()) {
        profileId = selected->data(0, Qt::UserRole).toString();
        context = selected->data(0, Qt::UserRole + 2).value<navidog::CatalogNode>();
        for (auto* item = selected->parent(); item; item = item->parent()) {
            const auto parent = item->data(0, Qt::UserRole + 2).value<navidog::CatalogNode>();
            if (context.database.isEmpty()) context.database = parent.database;
            if (context.schema.isEmpty()) context.schema = parent.schema;
        }
    }
    if (profileId.isEmpty()) {
        if (const auto* current = dynamic_cast<WorkspacePane*>(tabs_->currentWidget())) {
            profileId = current->profileId;
            context.database = current->database;
            if (const auto* query = dynamic_cast<const QueryPane*>(current)) context.schema = query->schema;
        }
        if (profileId.isEmpty()) profileId = connection_->currentData().toString();
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == profileId; });
    if (profile != profiles_.cend() && profile->driver != DatabaseKind::SQLite && context.database.isEmpty())
        context.database = profile->database;
    if (profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite) {
        // The connection already identifies the file; the tree may display a friendly database name.
        context.database.clear();
        context.schema.clear();
    }
    return context;
}

void MainWindow::openQueryLibrary(const QString& requestedId, const QString& requestedDb, const QString& requestedSchema) {
    auto id = requestedId;
    auto db = requestedDb;
    auto schema = requestedSchema;
    if (id.isEmpty()) {
        const auto context = quickEntryContext(id);
        db = context.database;
        schema = context.schema;
    }
    if (id.isEmpty()) { status_->setText("请先选择数据库连接"); return; }
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto* pane = dynamic_cast<QueryLibrary*>(tabs_->widget(i));
            pane && pane->profileId == id && pane->database == db && pane->schema == schema) {
            pane->refresh();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto* pane = new QueryLibrary(id, db, schema, queryDirectory(dataDirectory_, id, db, schema));
    auto* layout = new QVBoxLayout(pane);
    auto* tools = new QHBoxLayout;
    auto* open = new navidog::ui::Button("打开", "openSavedQuery", Icon::Open);
    auto* import = new navidog::ui::Button("导入 SQL…", "importSavedQuery", Icon::Import);
    auto* rename = new navidog::ui::Button("重命名…", "renameSavedQuery", Icon::Edit);
    auto* remove = new navidog::ui::Button("移到废纸篓", "removeSavedQuery", Icon::Remove);
    auto* create = new navidog::ui::Button("新建查询语句…", "newLibraryQuery", Icon::NewQuery);
    for (auto* button : {open, create, import, rename, remove}) tools->addWidget(button);
    tools->addStretch();
    pane->filter = new navidog::ui::TextInput;
    pane->filter->setPlaceholderText("搜索查询名称");
    pane->filter->addAction(navidog::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
    tools->addWidget(pane->filter);
    layout->addLayout(tools);
    pane->grid = new navidog::ui::ObjectGrid;
    pane->grid->setObjectName("savedQueriesGrid");
    pane->grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    pane->grid->setSelectionMode(QAbstractItemView::SingleSelection);
    pane->grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    pane->model = new QStandardItemModel(pane->grid);
    pane->model->setHorizontalHeaderLabels({"名称", "修改时间"});
    pane->grid->setModel(pane->model);
    pane->grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    pane->grid->setColumnWidth(1, 168);
    layout->addWidget(pane->grid);
    pane->hint = new QLabel;
    pane->hint->setObjectName("muted");
    layout->addWidget(pane->hint);
    const auto openSelected = [this, pane, id, db, schema] {
        const auto name = pane->selectedName();
        if (name.isEmpty()) return;
        try {
            const auto path = pane->folder.filePath(name);
            const auto canonical = QFileInfo(path).canonicalFilePath();
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto* query = dynamic_cast<QueryPane*>(tabs_->widget(i)); query && !canonical.isEmpty() && query->script.path == canonical) {
                    tabs_->setCurrentIndex(i); return;
                }
            newQuery({}, id, db, navidog::WorkspaceTabKind::Query, schema);
            currentPane()->openScriptFile(canonical.isEmpty() ? path : canonical);
        } catch (const std::exception& e) { showError("打开查询失败", QString::fromUtf8(e.what())); }
    };
    const auto editableSelection = [this, pane] {
        const auto name = pane->selectedName();
        if (name.isEmpty()) return QString{};
        const auto path = QFileInfo(pane->folder.filePath(name)).canonicalFilePath();
        for (int i = 0; i < tabs_->count(); ++i)
            if (auto* query = dynamic_cast<QueryPane*>(tabs_->widget(i)); query && !path.isEmpty() && query->script.path == path) {
                status_->setText("请先关闭正在编辑该查询的标签页");
                return QString{};
            }
        return name;
    };
    connect(open, &QToolButton::clicked, pane, openSelected);
    connect(pane->grid, &QTableView::doubleClicked, pane, [pane, openSelected](const QModelIndex& index) {
        pane->grid->afterDoubleClick(index, [openSelected](const QModelIndex&) { openSelected(); });
    });
    connect(create, &QToolButton::clicked, pane, [this, pane] {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [pane](const auto& item) { return item.id == pane->profileId; });
        auto metadata = profile == profiles_.cend() ? navidog::MetadataSnapshotPtr{}
            : metadata_->snapshot(*profile, pane->database, pane->schema);
        createLibraryQuery(*pane, preferences_, profile == profiles_.cend() ? nullptr : &*profile,
                           std::move(metadata));
    });
    connect(pane->filter, &QLineEdit::textChanged, pane, [pane] { pane->refresh(); });
    connect(import, &QToolButton::clicked, pane, [this, pane] {
        const auto path = QFileDialog::getOpenFileName(this, "导入 SQL 到查询库", {}, "SQL 文件 (*.sql)");
        if (path.isEmpty()) return;
        const auto name = askQueryName(this, QFileInfo(path).completeBaseName());
        if (name.isEmpty()) return;
        try {
            const auto document = navidog::readScriptDocument(path);
            if (!pane->folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
            const auto target = pane->folder.filePath(name);
            if (QFileInfo::exists(target)) throw std::runtime_error("查询库中已有同名文件");
            navidog::writeScriptDocument(document, target, document.text, false);
            pane->refresh();
        } catch (const std::exception& e) { showError("导入查询失败", QString::fromUtf8(e.what())); }
    });
    connect(rename, &QToolButton::clicked, pane, [this, pane, editableSelection] {
        const auto old = editableSelection();
        if (old.isEmpty()) return;
        const auto name = askQueryName(this, QFileInfo(old).completeBaseName());
        if (name.isEmpty() || name == old) return;
        if (!pane->folder.rename(old, name)) showError("重命名失败", "同名查询已存在或查询库不可写。");
        pane->refresh();
    });
    connect(remove, &QToolButton::clicked, pane, [this, pane, editableSelection] {
        const auto name = editableSelection();
        if (name.isEmpty()) return;
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        if (navidog::ui::MessageDialog::question(this, "移除查询", QString("将 %1 移到废纸篓？").arg(name),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        QFile file(pane->folder.filePath(name));
        if (!file.moveToTrash()) showError("移除失败", file.errorString());
#endif
        pane->refresh();
    });
    pane->refresh();
    QStringList scope{connection_->itemText(connection_->findData(id))};
    if (!db.isEmpty()) scope << db;
    if (!schema.isEmpty() && schema != db) scope << schema;
    tabs_->setCurrentIndex(addWorkspaceTab(pane, "查询库 · " + scope.join(" / "),
                                          navidog::ui::objectIcon("querySnippets")));
}

void MainWindow::saveQueryInLibrary(QueryPane* query) {
    if (!query || query->kind != navidog::WorkspaceTabKind::Query || query->profileId.isEmpty()) {
        status_->setText("请先打开带数据库连接的查询编辑器"); return;
    }
    if (!query->scriptReady() || query->editor->largeDocument()) {
        status_->setText("请使用保存 SQL 将大文件写入磁盘");
        return;
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [query](const auto& p) { return p.id == query->profileId; });
    const bool sqlite = profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite;
    const auto folder = queryDirectory(dataDirectory_, query->profileId, sqlite ? QString{} : query->database,
                                       sqlite ? QString{} : query->schema);
    const auto name = askQueryName(this, QFileInfo(query->script.path).completeBaseName());
    if (name.isEmpty()) return;
    try {
        if (!folder.mkpath(".")) throw std::runtime_error("无法创建查询库目录");
        const auto path = folder.filePath(name);
        const auto document = navidog::writeScriptDocument(query->script, path, query->editor->toPlainText(), false);
        query->script = document;
        query->editor->document()->setModified(false);
        emit query->documentChanged();
        status_->setText("已保存到查询库");
    } catch (const std::exception& e) { showError("保存到查询库失败", QString::fromUtf8(e.what())); }
}

MySqlAccountsPane *MainWindow::openMySqlAccounts(const QString &id, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || !navidog::supportsMySqlAccountWorkbench(profile->driver))
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *pane = qobject_cast<MySqlAccountsPane *>(tabs_->widget(i));
        if (pane && pane->profileId == id) {
            tabs_->setCurrentIndex(i);
            if (readNow)
                pane->refresh();
            return pane;
        }
    }
    auto *pane = new MySqlAccountsPane(*profile, [this, id] {
        return databaseToolProfile(id, navidog::CatalogNode{});
    });
    const auto index = addWorkspaceTab(pane, profile->name + " · 用户与权限",
                                       navidog::ui::objectIcon("users"));
    tabs_->setCurrentIndex(index);
    if (readNow)
        pane->refresh();
    return pane;
}

void MainWindow::attachEventEditor(EventEditorPane *pane, const QString &title, WorkspacePane *list,
                                   std::function<void()> refresh) {
    tabs_->setCurrentIndex(addWorkspaceTab(pane, title, navidog::ui::objectIcon("events")));
    pane->closeRequested = [this, pane] { requestCloseWorkspaceTab(pane); };
    pane->saved = [this, pane, list = QPointer<WorkspacePane>(list), refresh = std::move(refresh)] {
        const bool active = tabs_->currentWidget() == pane;
        requestCloseWorkspaceTab(pane);
        if (active && list)
            tabs_->setCurrentWidget(list);
        status_->setText("事件已保存");
        if (refresh)
            QTimer::singleShot(0, this, refresh);
    };
}

ScheduledJobsPane *MainWindow::openScheduledJobs(const QString &id, const navidog::CatalogNode &scope, bool readNow) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !navidog::supportsScheduledJobs(found->driver))
        return nullptr;
    auto profile = navidog::scopeDatabase(*found, scope);
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *list = dynamic_cast<ScheduledJobsPane *>(tabs_->widget(i));
        if (list && list->profileId == id && list->database == profile.database &&
            list->property("eventSchema").toString() == scope.schema) {
            tabs_->setCurrentIndex(i);
            if (readNow) list->refresh();
            return list;
        }
    }

    auto *list = new ScheduledJobsPane(profile, service_, [this, id, scope] { return databaseToolProfile(id, scope); });
    list->setProperty("eventSchema", scope.schema);
    list->editRequested = [this, id, scope, list](const auto &job) { openScheduledJobEditor(id, scope, job, list); };
    tabs_->setCurrentIndex(addWorkspaceTab(list, navidog::scheduledJobsName(profile.driver) + " · 事件",
                                          navidog::ui::objectIcon("events")));
    if (readNow) list->refresh();
    return list;
}

void MainWindow::openScheduledJobEditor(const QString &id, const navidog::CatalogNode &scope,
                                       const navidog::ScheduledJob &job, ScheduledJobsPane *list,
                                       const QJsonObject &state) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !navidog::supportsScheduledJobs(found->driver)) return;
    auto profile = navidog::scopeDatabase(*found, scope);
    auto *pane = new ScheduledJobEditor(profile, job, service_, [this, id, scope] { return databaseToolProfile(id, scope); });
    pane->setProperty("eventSchema", scope.schema);
    if (!state.isEmpty()) pane->restoreDraft(state);
    attachEventEditor(pane, job.key.isEmpty() ? QString("新建事件") : "事件 · " + job.name, list,
        [list = QPointer<ScheduledJobsPane>(list)] { if (list) list->refresh(); });
}

void MainWindow::openMysqlEventEditor(const QString &id, const navidog::CatalogNode &scope,
                                     const navidog::MysqlEventDefinition &definition, QueryPane *list,
                                     const QString &listSql, const QJsonObject &state) {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (found == profiles_.cend() || !navidog::supportsMysqlEvents(found->driver)) return;
    auto profile = *found;
    profile.database = scope.database;
    auto target = scope;
    if (!definition.schema.isEmpty()) target.schema = definition.schema;
    auto *pane = new MysqlEventPane(profile, definition, service_, [this, id, target] { return databaseToolProfile(id, target); });
    if (!state.isEmpty()) pane->restoreDraft(state);
    attachEventEditor(pane, definition.draft.name.isEmpty() ? QString("新建事件") : "事件 · " + definition.draft.name, list,
        [this, list = QPointer<QueryPane>(list), listSql] { if (list) querySessions_->run(*list, listSql); });
}

bool MainWindow::restoreEventWorkspace(const QJsonObject &state) {
    const auto kind = state["kind"].toString();
    navidog::CatalogNode scope;
    scope.kind = "database";
    scope.database = state["database"].toString();
    scope.schema = state["schema"].toString();
    const auto id = state["profileId"].toString();
    if (kind == "mysqlEventEditor")
        openMysqlEventEditor(id, scope, MysqlEventPane::restoredDefinition(state), nullptr, {}, state);
    else if (kind == "mysqlEventList")
        openMysqlEventList(id, scope, false);
    else if (kind == "scheduledJobs")
        openScheduledJobs(id, scope, false);
    else if (kind == "scheduledJobEditor")
        openScheduledJobEditor(id, scope, ScheduledJobEditor::restoredJob(state), nullptr, state);
    else
        return false;
    return true;
}

ServerAccountsPane *MainWindow::openServerAccounts(const QString &id, const QString &requested, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || navidog::accountEngine(profile->driver)==navidog::AccountEngine::None)
        return nullptr;
    if (navidog::supportsMySqlAccountWorkbench(profile->driver)) {
        openMySqlAccounts(id,readNow);
        return nullptr;
    }
    navidog::CatalogNode context;
    if (!navidog::usesOracleSql(profile->driver) && !navidog::isFileDatabase(profile->driver) &&
        !navidog::isRedisFamily(profile->driver))
        context.database=requested;
    const auto database=navidog::scopeDatabase(*profile,context).database;
    for (int i=0;i<tabs_->count();++i) {
        auto *pane=qobject_cast<ServerAccountsPane *>(tabs_->widget(i));
        if (!pane || pane->profileId!=id || pane->database!=database) continue;
        tabs_->setCurrentIndex(i);
        if (readNow) pane->refresh();
        return pane;
    }
    auto *pane=new ServerAccountsPane(*profile,database,[this,id,context] {
        return databaseToolProfile(id,context);
    });
    const auto index=addWorkspaceTab(pane,profile->name+
        (database.isEmpty() ? "" : " / "+database)+" · 用户与权限", navidog::ui::objectIcon("users"));
    tabs_->setCurrentIndex(index);
    if (readNow) pane->refresh();
    return pane;
}

void MainWindow::browseServerObjects(bool events) {
    QString id;
    const auto context = quickEntryContext(id);
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == id; });
    if (profile == profiles_.cend()) { status_->setText("请先选择数据库连接"); return; }
    if (!events) {
        openServerAccounts(id, context.database);
    } else if (navidog::supportsScheduledJobs(profile->driver)) {
        openScheduledJobs(id, context, true);
    } else {
        openMysqlEventList(id, context, true);
    }
}

void MainWindow::openMysqlEventList(const QString &id, const navidog::CatalogNode &context, bool readNow) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend()) return;
    QString sql;
    switch (profile->driver) {
    case DatabaseKind::MySQL:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::OceanBase:
        sql = "SELECT EVENT_SCHEMA, EVENT_NAME, STATUS, EVENT_TYPE, EXECUTE_AT, "
              "INTERVAL_VALUE, INTERVAL_FIELD, LAST_EXECUTED FROM information_schema.EVENTS "
              "WHERE EVENT_SCHEMA = DATABASE() ORDER BY EVENT_NAME";
        if (context.database.isEmpty()) { status_->setText("请先选择要查看事件的数据库"); return; }
        break;
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
        if (context.database.isEmpty()) { status_->setText("请先选择 B 兼容模式数据库"); return; }
        sql = context.schema.isEmpty() ? QString("SHOW EVENTS")
            : "SHOW EVENTS IN " + navidog::quoteIdentifier(context.schema, profile->driver);
        break;
    default: break;
    }
    const QString title = "事件";
    if (sql.isEmpty()) { status_->setText(navidog::databaseKindName(profile->driver) + " 暂无 " + title + " 列表入口"); return; }
    const auto kind = profile->driver;
    const auto attachActions = [this, id, context, kind, sql](QueryPane* list) {
        if (list->findChild<QWidget*>("serverObjectActions")) return;
        list->run->setText("刷新列表");
        navidog::ui::setButtonIcon(list->run, Icon::Refresh, Qt::white);
        auto* actions = new QWidget(list);
        actions->setObjectName("serverObjectActions");
        auto* tools = new QHBoxLayout(actions);
        tools->setContentsMargins(8, 3, 8, 3);
        const auto add = [actions, tools](const QString& title, const QString& name, Icon icon,
                                          std::function<void()> handler) {
            auto* button = new navidog::ui::Button(title, name, icon);
            tools->addWidget(button);
            QObject::connect(button, &QToolButton::clicked, actions, std::move(handler));
        };
        const auto runChange = [this, id, context, sql, guard = QPointer<QueryPane>(list)](const QString& statement) {
            newQuery(statement, id, context.database, navidog::WorkspaceTabKind::Query, context.schema);
            auto* operation = currentPane();
            querySessions_->run(*operation, statement);
            if (!operation->executing) return;
            const auto session = operation->sessionId;
            auto completion = std::make_shared<QMetaObject::Connection>();
            *completion = connect(&service_, &navidog::QueryService::completed, operation,
                [this, session, guard, sql, completion](const navidog::QueryOutcome& result) {
                    if (result.sessionId != session) return;
                    disconnect(*completion);
                    if (guard && result.result.error.isEmpty() && !result.result.cancelled)
                        QTimer::singleShot(0, guard, [this, guard, sql] { if (guard) querySessions_->run(*guard, sql); });
                });
        };
        if (navidog::supportsMysqlEvents(kind)) {
            const auto selectedEvent = [this, list, kind] {
                const auto selection = list->table->currentIndex();
                const auto &rows = list->model->result().rows;
                if (!selection.isValid() || selection.row() >= rows.size()) {
                    status_->setText("请先选中一个事件");
                    return QString{};
                }
                return rows.at(selection.row()).value(navidog::usesGaussEvents(kind) ? 0 : 1).toString();
            };
            const auto selectedSchema = [list, context, kind] {
                if (!navidog::usesGaussEvents(kind) || !context.schema.isEmpty()) return context.schema;
                const auto row = list->table->currentIndex().row();
                return list->model->result().rows.value(row).value(1).toString();
            };
            const auto qualifiedEvent = [selectedEvent, selectedSchema, context, kind] {
                const auto name = selectedEvent();
                if (kind == DatabaseKind::OceanBase)
                    return name.isEmpty() ? QString{} : navidog::quoteIdentifier(name, kind);
                const auto scope = navidog::usesGaussEvents(kind) ? selectedSchema() : context.database;
                return name.isEmpty() || scope.isEmpty() ? QString{} :
                    navidog::quoteIdentifier(scope, kind) + "." + navidog::quoteIdentifier(name, kind);
            };
            const auto openDesigner = [this, id, context, sql, guard = QPointer<QueryPane>(list)](const QString &name, const QString &schema) {
                auto found = std::find_if(profiles_.begin(), profiles_.end(),
                    [&](const auto &profile) { return profile.id == id; });
                if (found == profiles_.end())
                    return;
                if (found->readOnly && name.isEmpty()) {
                    status_->setText("只读连接无法新建事件");
                    return;
                }
                if (!promptPassword(*found) || !guard)
                    return;
                auto target = *found;
                target.database = context.database;
                const auto request = QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (!service_.readMysqlEvent(target, name, request, schema)) {
                    status_->setText("有数据库操作正在运行，请稍后重试");
                    return;
                }
                status_->setText("正在读取事件设置…");
                auto completion = std::make_shared<QMetaObject::Connection>();
                *completion = connect(&service_, &navidog::QueryService::mysqlEventCompleted, guard,
                    [this, id, context, request, completion, guard, sql](const QString &reply, const navidog::MysqlEventResult &result) {
                        if (reply != request)
                            return;
                        disconnect(*completion);
                        if (result.cancelled) {
                            status_->setText("已停止读取事件");
                            return;
                        }
                        if (!result.error.isEmpty()) {
                            showError("无法打开事件", result.error);
                            return;
                        }
                        status_->clear();
                        openMysqlEventEditor(id, context, result.definition, guard, sql);
                    });
            };
            add("新建事件…", "newServerEvent", Icon::Add, [openDesigner, context] { openDesigner({}, context.schema); });
            const auto usesFormForDefinition = navidog::usesGaussEvents(kind) || kind == DatabaseKind::OceanBase;
            if (!usesFormForDefinition) add("查看定义", "viewServerEventDefinition", Icon::Document, [this, id, context, qualifiedEvent] {
                const auto name = qualifiedEvent();
                if (name.isEmpty())
                    return;
                const auto statement = "SHOW CREATE EVENT " + name;
                newQuery(statement, id, context.database, navidog::WorkspaceTabKind::Definition, context.schema);
                tabs_->setTabText(tabs_->currentIndex(), "事件定义");
                querySessions_->run(*currentPane(), statement);
            });
            add(usesFormForDefinition ? "查看 / 编辑事件…" : "编辑事件…", "editServerEvent", Icon::Edit,
                [openDesigner, selectedEvent, selectedSchema] {
                const auto name = selectedEvent();
                if (!name.isEmpty())
                    openDesigner(name, selectedSchema());
            });
            const struct {
                QString title;
                QString command;
                Icon icon;
            } operations[] = {
                {"启用", "ENABLE", Icon::Check},
                {"停用", "DISABLE", Icon::Pause},
                {"删除", "DROP", Icon::Remove},
            };
            for (const auto& operation : operations) {
                if ((kind == DatabaseKind::OceanBase || navidog::usesGaussEvents(kind)) && operation.command != "DROP")
                    continue;
                add(operation.title, "event" + operation.command, operation.icon, [this, qualifiedEvent, runChange, operation] {
                    const auto name = qualifiedEvent();
                    if (name.isEmpty()) return;
                    const auto note = operation.command == "ENABLE" ? "。启用后将按已有计划运行。" : "？";
                    if (navidog::ui::MessageDialog::question(this, operation.title + "事件",
                            operation.title + "事件 " + name + note,
                            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
                    runChange(operation.command == "DROP" ? "DROP EVENT " + name :
                              "ALTER EVENT " + name + " " + operation.command);
                });
            }
        }
        tools->addStretch();
        if (tools->count() > 1)
            static_cast<QVBoxLayout*>(list->layout())->insertWidget(2, actions);
        else actions->hide();
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* query = dynamic_cast<QueryPane*>(tabs_->widget(i));
        if (query && query->kind == navidog::WorkspaceTabKind::Definition && query->profileId == id &&
            query->database == context.database && query->schema == context.schema && query->editor->toPlainText() == sql) {
            tabs_->setCurrentIndex(i);
            query->editor->setReadOnly(true);
            query->setProperty("mysqlEventList", true);
            attachActions(query);
            if (readNow) querySessions_->run(*query, sql);
            return;
        }
    }
    newQuery(sql, id, context.database, navidog::WorkspaceTabKind::Definition, context.schema);
    auto* query = currentPane();
    if (!query) return;
    query->editor->setReadOnly(true);
    query->setProperty("mysqlEventList", true);
    query->setProperty("queryBaseTitle", title);
    attachActions(query);
    tabs_->setTabText(tabs_->currentIndex(), title);
    if (readNow) querySessions_->run(*query, sql);
}

void MainWindow::showQuickBi() {
    navidog::QueryResult result;
    navidog::ui::ExportContext context;
    if (const auto* query = currentPane()) {
        const auto* grid = qobject_cast<QTableView*>(query->resultTabs->currentWidget());
        const auto* model = grid ? dynamic_cast<ResultModel*>(grid->model()) : query->model;
        if (model) result = model->result();
        context = query->resultExportContext;
    } else if (const auto* data = dynamic_cast<DataPane*>(tabs_->currentWidget())) {
        result = data->cachedRows();
        context = data->exportContext();
    }
    if (result.rows.isEmpty()) {
        auto* item = navigation_->currentItem();
        if (item && item->data(0, Qt::UserRole + 2).value<navidog::CatalogNode>().kind == "table")
            tableTaskDialog(item, navidog::TableAction::BuildBI);
        else status_->setText("请先运行查询、加载数据页或选择一张表");
        return;
    }
    auto* dialog = new navidog::ui::Dialog(this);
    dialog->setObjectName("quickBiDialog");
    dialog->setWindowTitle("BI 图表");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(790, 620);
    auto* layout = new QVBoxLayout(dialog);
    auto* tools = new QHBoxLayout;
    auto* category = new navidog::ui::Select;
    auto* metric = new navidog::ui::Select;
    category->setObjectName("biCategory");
    metric->setObjectName("biMetric");
    category->addItems(result.columns);
    metric->addItems(result.columns);
    for (int col = 0; col < result.columns.size(); ++col) {
        if (std::any_of(result.rows.cbegin(), result.rows.cend(), [col](const auto& row) {
            bool ok = false;
            const auto cell = row.value(col);
            const auto value = cell.toDouble(&ok);
            return ok && !cell.isNull() && std::isfinite(value);
        })) { metric->setCurrentIndex(col); break; }
    }
    tools->addWidget(new QLabel("分类列")); tools->addWidget(category, 1);
    tools->addWidget(new QLabel("数值列")); tools->addWidget(metric, 1);
    auto* save = new navidog::ui::Button("导出 PNG…", "exportQuickBi");
    tools->addWidget(save);
    layout->addLayout(tools);
    auto* chart = new ResultChart(std::move(result));
    chart->setObjectName("quickResultChart");
    layout->addWidget(chart, 1);
    auto* info = new QLabel("图表使用当前缓存结果，最多绘制前 24 条有数值的记录。");
    info->setObjectName("muted");
    layout->addWidget(info);
    const auto update = [chart, category, metric] { chart->setColumns(category->currentIndex(), metric->currentIndex()); };
    connect(category, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, update);
    connect(metric, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, update);
    connect(save, &QToolButton::clicked, dialog, [this, dialog, chart, context] {
        const auto path = navidog::ui::chooseExportFile(dialog, "导出 BI 图表", context, "BI图表", "PNG (*.png)");
        if (path.isEmpty()) return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || !chart->grab().save(&file, "PNG") || !file.commit())
            showError("图表导出失败", file.errorString());
    });
    update();
    dialog->show();
}
