#include "query_snippet_controller.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "components.hpp"
#include "editor_sql_tools.hpp"
#include "export_paths.hpp"
#include "sql_outline.hpp"
#include "navidog/node_actions.hpp"
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace {
QString savedQuery(const QString &path, const QString &profile, const QString &database, const QString &name) {
    if (name.contains(QRegularExpression("[\\\\/:*?\"<>|\\x00-\\x1f]")) || name.startsWith('.') || name.size() > 140)
        throw std::runtime_error("查询库引用名称无效");
    const QDir folder(navidog::queryLibraryDirectory(QFileInfo(path).absolutePath(), profile, database, {}));
    const QFileInfo info(folder.filePath(name + ".sql"));
    if (info.isSymLink() || !info.isFile() || info.size() > 256 * 1024)
        throw std::runtime_error(("查询库中找不到查询或文件超过 256 KiB：" + name).toStdString());
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly)) throw std::runtime_error(file.errorString().toStdString());
    const auto bytes = file.read(256 * 1024 + 1);
    if (bytes.size() > 256 * 1024) throw std::runtime_error("查询库文件超过 256 KiB");
    return QString::fromUtf8(bytes);
}
}
QuerySnippetController::QuerySnippetController(QString path, NavigationPane &navigation, QWidget *owner)
    : QObject(owner),path_(std::move(path)),navigation_(navigation),owner_(owner) {
    try { reload(); }
    catch (const std::exception &error) {
        const auto message = QString::fromUtf8(error.what());
        QTimer::singleShot(0,this,[this,message]{ emit errorOccurred("读取查询片段失败",message); });
    }
    connect(&navigation_,&NavigationPane::snippetRequested,this,&QuerySnippetController::open);
}
void QuerySnippetController::reload() {
    library_ = navidog::loadQuerySnippets(path_);
    navigation_.setSnippetLibrary(library_);
    for (auto *pane : owner_->findChildren<QuerySnippetPane *>()) pane->updateGroups(library_);
    refreshCompletions();
    emit libraryChanged();
}
void QuerySnippetController::refreshCompletions() {
    panes_.erase(std::remove_if(panes_.begin(),panes_.end(),[](const auto &p){return !p;}),panes_.end());
    for (const auto &pane : panes_) updateCompletions(*pane, *pane->editor);
    for (auto *pane : owner_->findChildren<QuerySnippetPane *>()) updateCompletions(*pane, *pane->sqlEditor());
}
void QuerySnippetController::updateCompletions(const WorkspacePane &pane, SqlEditor &editor) {
    QVector<QPair<QString,QString>> candidates;
    for (const auto &snippet : library_.snippets)
        if (!snippet.archived && snippet.profileId == pane.profileId && snippet.database == pane.database)
            candidates << qMakePair(snippet.name, snippet.description);
    editor.setSnippetCompletions(std::move(candidates));
}
void QuerySnippetController::bind(QueryPane &pane) {
    panes_ << &pane;
    bindEditor(pane, *pane.editor);
    connect(&pane,&QueryPane::contextChangeRequested,this,[this]{QTimer::singleShot(0,this,[this]{refreshCompletions();});});
    updateCompletions(pane, *pane.editor);
}
void QuerySnippetController::bindEditor(WorkspacePane &pane, SqlEditor &editor) {
    editor.setProperty("querySnippetActions", true);
    connect(&editor,&SqlEditor::saveSnippetRequested,this,[this,&pane,&editor] {
        if (!navidog::isMySqlFamily(editor.databaseKind())) {
            emit errorOccurred("无法保存片段","请切换到 MySQL 系列数据库的查询标签。"); return;
        }
        if (!editor.hasBoundedSqlSelection()) return;
        edit(pane.profileId,pane.database,{},editor.selectedSqlOrAll());
    });
    connect(&editor,&SqlEditor::insertSnippetRequested,this,[this,&pane,&editor] {
        refreshCompletions();
        const QPointer<SqlEditor> target(&editor);
        const auto profile = pane.profileId;
        const auto database = pane.database;
        navidog::ui::Dialog dialog(owner_);
        dialog.setObjectName("insertSnippetDialog"); dialog.setWindowTitle("插入片段引用"); dialog.resize(540,420);
        auto *layout = new QVBoxLayout(&dialog);
        auto *filter = new navidog::ui::TextInput;
        filter->setPlaceholderText("搜索名称或描述"); layout->addWidget(filter);
        auto *list = new QListWidget; layout->addWidget(list);
        const auto fill = [&] {
            list->clear();
            for (const auto &s : library_.snippets) if (!s.archived && s.profileId == profile && s.database == database &&
                (s.name.contains(filter->text(),Qt::CaseInsensitive) || s.description.contains(filter->text(),Qt::CaseInsensitive))) {
                auto *item = new QListWidgetItem(s.name,list); item->setData(Qt::UserRole,s.name); item->setToolTip(s.description);
            }
            if (list->count()) list->setCurrentRow(0);
        };
        connect(filter,&QLineEdit::textChanged,&dialog,[&]{fill();}); fill();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText("插入引用");
        buttons->button(QDialogButtonBox::Cancel)->setText("取消"); layout->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        connect(list,&QListWidget::itemDoubleClicked,&dialog,[&]{dialog.accept();});
        if (dialog.exec() == QDialog::Accepted && target && list->currentItem())
            target->insertPlainText("{{snippet: " + list->currentItem()->data(Qt::UserRole).toString() + "}}");
    });
}
QString QuerySnippetController::expand(const QString &profile, const QString &database, const QString &sql) const {
    // Read at execution time, so every query sees the latest persisted edit.
    return expandStoredQuerySnippets(path_,profile,database,sql);
}
namespace {
bool sameSnippetContent(const navidog::QuerySnippet &a, const navidog::QuerySnippet &b) {
    return a.name == b.name && a.description == b.description && a.groupId == b.groupId && a.sql == b.sql;
}

QWidget *snippetField(const QString &title, QWidget *control, QWidget *buddy = nullptr) {
    auto *field = new QWidget;
    auto *column = new QVBoxLayout(field);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(4);
    auto *label = new QLabel(title);
    label->setObjectName("snippetFieldLabel");
    auto *focus = buddy ? buddy : control;
    label->setBuddy(focus);
    focus->setAccessibleName(title);
    column->addWidget(label);
    column->addWidget(control);
    return field;
}
}

QuerySnippetPane::QuerySnippetPane(navidog::QuerySnippet baseline, const navidog::QuerySnippet &draft,
                                   const navidog::QuerySnippetLibrary &library, bool outlineOpen)
    : baseline_(std::move(baseline)), name_(new navidog::ui::TextInput(this)),
      description_(new navidog::ui::TextInput(this)),
      groups_(new navidog::ui::ContextSelect(this, navidog::ui::ContextSelect::View::Tree)),
      editor_(new SqlEditor(this)), feedback_(new QLabel(this)) {
    using Icon = navidog::ui::QuickActionIcon;
    profileId = baseline_.profileId;
    database = baseline_.database;
    setObjectName("querySnippetPane");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *header = new QWidget;
    header->setObjectName("snippetMetadata");
    metadata_ = new QHBoxLayout(header);
    metadata_->setContentsMargins(12, 8, 12, 9);
    metadata_->setSpacing(12);
    auto *scope = new QWidget;
    scope->setObjectName("snippetDatabaseScope");
    scope->setMinimumHeight(28);
    auto *scopeLayout = new QHBoxLayout(scope);
    scopeLayout->setContentsMargins(8, 0, 8, 0);
    scopeLayout->setSpacing(6);
    auto *databaseIcon = new QLabel;
    databaseIcon->setPixmap(navidog::ui::quickActionIcon(Icon::Database, false).pixmap(15, 15));
    scopeLayout->addWidget(databaseIcon);
    auto *context = new QLabel(database.isEmpty() ? QString("未选择") : database);
    context->setTextFormat(Qt::PlainText);
    context->setToolTip(database);
    context->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    scopeLayout->addWidget(context, 1);

    name_->setObjectName("snippetName");
    name_->setMaxLength(140);
    name_->setText(draft.name);
    name_->setReadOnly(!baseline_.name.isEmpty());
    name_->setToolTip("片段名称在工作区内唯一，保存后用于 SQL 引用");
    description_->setObjectName("snippetDescription");
    description_->setMaxLength(4000);
    description_->setText(draft.description);
    description_->setPlaceholderText("可选");
    groups_->setObjectName("snippetGroup");
    groups_->setSearchPlaceholder("搜索片段分组…");
    groups_->setMinimumContentsLength(7);
    groups_->setIconSize({15, 15});
    groups_->setMinimumWidth(105);
    updateGroups(library);
    if (!draft.groupId.isEmpty() && groups_->findData(draft.groupId) < 0)
        groups_->addItem("分组已移除，请重新选择", draft.groupId);
    selectGroup(draft.groupId);
    auto *groupControl = new QWidget;
    auto *groupLayout = new QHBoxLayout(groupControl);
    groupLayout->setContentsMargins(0, 0, 0, 0);
    groupLayout->setSpacing(5);
    groupLayout->addWidget(groups_, 1);
    auto *newGroup = new navidog::ui::Button("新建分组", "newSnippetPaneGroup", Icon::NewFolder);
    newGroup->setEnabled(!profileId.isEmpty() && !database.isEmpty());
    groupLayout->addWidget(newGroup);
    connect(newGroup, &QToolButton::clicked, this, &QuerySnippetPane::newGroupRequested);
    const auto fieldRow = [](QWidget *first, QWidget *second, int firstStretch, int secondStretch) {
        auto *row = new QWidget;
        auto *fields = new QHBoxLayout(row);
        fields->setContentsMargins(0, 0, 0, 0);
        fields->setSpacing(12);
        fields->addWidget(first, firstStretch);
        fields->addWidget(second, secondStretch);
        return row;
    };
    auto *databaseField = snippetField("数据库", scope, context);
    databaseField->setMinimumWidth(105);
    databaseField->setMaximumWidth(185);
    auto *nameField = snippetField("名称", name_);
    nameField->setMinimumWidth(116);
    auto *descriptionField = snippetField("描述", description_);
    descriptionField->setMinimumWidth(128);
    auto *groupField = snippetField("分组", groupControl, groups_);
    groupField->setMinimumWidth(213);
    metadata_->addWidget(fieldRow(databaseField, nameField, 2, 3), 2);
    metadata_->addWidget(fieldRow(descriptionField, groupField, 3, 4), 3);
    layout->addWidget(header);

    auto *toolbar = new QWidget;
    toolbar->setObjectName("snippetEditorToolbar");
    auto *tools = new QHBoxLayout(toolbar);
    tools->setContentsMargins(9, 3, 10, 3);
    tools->setSpacing(6);
    auto *outlineToggle = new navidog::ui::Button("结构导航", "toggleSnippetOutline", Icon::Outline);
    auto *find = new navidog::ui::Button("查找", "findSnippetSql", Icon::Search);
    auto *format = new navidog::ui::Button("格式化 SQL", "formatSnippetSql", Icon::Format);
    auto *convert = new navidog::ui::Button("转换 SQL…", "convertSnippetSql", Icon::Compare);
    auto *optimize = new navidog::ui::Button("本地优化…", "optimizeSnippetSql", Icon::Settings);
    for (auto *button : {outlineToggle, find, format, convert, optimize})
        tools->addWidget(button);
    connect(format, &QToolButton::clicked, this, &QuerySnippetPane::formatRequested);
    connect(convert, &QToolButton::clicked, this, [this] { openSqlTool(EditorSqlTool::Convert); });
    connect(optimize, &QToolButton::clicked, this, [this] { openSqlTool(EditorSqlTool::Optimize); });
    tools->addStretch();
    auto *save = new navidog::ui::PushButton("保存片段", this);
    save->setObjectName("saveSnippetPane");
    save->setProperty("primary", true);
    save->setIcon(navidog::ui::quickActionIcon(Icon::Save, false, Qt::white));
    save->setIconSize({15, 15});
    tools->addWidget(save);
    layout->addWidget(toolbar);

    auto *hint = new QLabel("引用片段 {{snippet: 名称}}   参数 {{param}}   引用查询 {{query: 名称}}");
    hint->setObjectName("snippetEditorHint");
    hint->setWordWrap(true);
    hint->setContentsMargins(12, 6, 12, 6);
    layout->addWidget(hint);
    editor_->setObjectName("snippetSql");
    editor_->setDiagnosticContext(navidog::DatabaseKind::MySQL, database);
    editor_->setPlainText(draft.sql);
    editorArea_ = new SqlEditorArea(editor_, outlineToggle, outlineOpen, this);
    layout->addWidget(editorArea_, 1);
    connect(find, &QToolButton::clicked, editor_, &SqlEditor::showFind);
    feedback_->setObjectName("snippetSaveError");
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setWordWrap(true);
    feedback_->setContentsMargins(12, 6, 12, 6);
    feedback_->hide();
    layout->addWidget(feedback_);
    connect(save, &QPushButton::clicked, this, &QuerySnippetPane::saveRequested);
    const auto update = [this] { showSaveError({}); emit changed(); };
    connect(name_, &QLineEdit::textChanged, this, update);
    connect(description_, &QLineEdit::textChanged, this, update);
    connect(groups_, qOverload<int>(&QComboBox::currentIndexChanged), this, update);
    connect(editor_, &SqlEditor::textChanged, this, update);
}

void QuerySnippetPane::resizeEvent(QResizeEvent *event) {
    WorkspacePane::resizeEvent(event);
    const auto direction = event->size().width() >= 680 ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
    if (metadata_->direction() != direction) metadata_->setDirection(direction);
}

navidog::QuerySnippet QuerySnippetPane::draft() const {
    auto snippet = baseline_;
    snippet.name = name_->text().trimmed();
    snippet.description = description_->text();
    snippet.groupId = groups_->currentData().toString();
    snippet.sql = editor_->textSnapshot();
    return snippet;
}

QJsonObject QuerySnippetPane::sessionState() const {
    const auto snippet = draft();
    QJsonObject state{{"kind", "querySnippet"}, {"profileId", profileId}, {"database", database},
                      {"id", snippet.id}, {"groupId", snippet.groupId}, {"outlineOpen", editorArea_->outlineOpen()}};
    if (!sameSnippetContent(baseline_, snippet)) {
        state["name"] = snippet.name;
        state["description"] = snippet.description;
        state["sql"] = snippet.sql;
    }
    return state;
}

bool QuerySnippetPane::dirty() const { return !sameSnippetContent(baseline_, draft()); }

QString QuerySnippetPane::tabTitle() const {
    const auto title = baseline_.name.isEmpty() ? QString("新建查询片段") : baseline_.name + " · 查询片段";
    return title + (dirty() ? " *" : "");
}

void QuerySnippetPane::updateGroups(const navidog::QuerySnippetLibrary &library) {
    const auto selected = groups_->currentData().toString();
    const QSignalBlocker blocker(groups_);
    groups_->clear();
    groups_->addItem("未分组", QString{});
    const auto icon = navidog::ui::quickActionIcon(navidog::ui::QuickActionIcon::Folder, false);
    for (const auto &group : library.groups)
        if (group.profileId == profileId && group.database == database)
            groups_->addTreeItem(icon, group.name, library.groupPath(group.id), group.id, group.parentId);
    if (!selected.isEmpty() && groups_->findData(selected) < 0)
        groups_->addItem("分组已移除，请重新选择", selected);
    groups_->setCurrentIndex(qMax(0, groups_->findData(selected)));
    groups_->refreshDisplay();
}

void QuerySnippetPane::selectGroup(const QString &id) {
    if (const auto index = groups_->findData(id); index >= 0) groups_->setCurrentIndex(index);
}

void QuerySnippetPane::showSaveError(const QString &message) {
    feedback_->setText(message);
    feedback_->setVisible(!message.isEmpty());
}

void QuerySnippetPane::markSaved(navidog::QuerySnippet snippet) {
    baseline_ = std::move(snippet);
    name_->setReadOnly(true);
    showSaveError("片段已保存");
    emit changed();
}

void QuerySnippetPane::focusEditor() {
    if (name_->isReadOnly()) editor_->setFocus();
    else name_->setFocus();
}

void QuerySnippetPane::setSqlTools(const EditorSqlTools &tools) {
    sqlTools_ = &tools;
    editor_->setSqlToolsEnabled(true, true);
    connect(editor_, &SqlEditor::conversionRequested, this, [this] { openSqlTool(EditorSqlTool::Convert); });
    connect(editor_, &SqlEditor::optimizationRequested, this, [this] { openSqlTool(EditorSqlTool::Optimize); });
}

void QuerySnippetPane::openSqlTool(EditorSqlTool tool) {
    if (sqlTools_ && !property("closingWorkspace").toBool())
        sqlTools_->open(*this, *editor_, tool, profileId, database, {});
}

void QuerySnippetController::openPane(navidog::QuerySnippet baseline, const navidog::QuerySnippet &draft,
                                       bool outlineOpen) {
    for (auto *pane : owner_->findChildren<QuerySnippetPane *>())
        if (pane->baseline().id == baseline.id && !pane->property("closingWorkspace").toBool()) {
            emit paneRequested(pane);
            return;
        }
    auto *pane = new QuerySnippetPane(std::move(baseline), draft, library_, outlineOpen);
    bindEditor(*pane, *pane->sqlEditor());
    updateCompletions(*pane, *pane->sqlEditor());
    connect(pane, &QuerySnippetPane::saveRequested, this, [this, pane] { save(*pane); });
    connect(pane, &QuerySnippetPane::newGroupRequested, this, [this, pane] {
        const QPointer<QuerySnippetPane> guarded(pane);
        const auto profile = pane->profileId;
        const auto database = pane->database;
        const auto id = createGroup(profile, database, {});
        if (guarded && !id.isEmpty()) guarded->selectGroup(id);
    });
    emit paneRequested(pane);
}

void QuerySnippetController::restorePane(const QJsonObject &state) {
    try {
        auto id = state["id"].toString();
        if (id.isEmpty()) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        navidog::QuerySnippet baseline;
        baseline.id = id;
        baseline.profileId = state["profileId"].toString();
        baseline.database = state["database"].toString();
        if (const auto *saved = library_.find(id)) baseline = *saved;
        else baseline.groupId = state["groupId"].toString();
        auto draft = baseline;
        if (state.contains("sql")) {
            if (baseline.name.isEmpty()) draft.name = state["name"].toString();
            draft.description = state["description"].toString();
            draft.groupId = state["groupId"].toString();
            draft.sql = state["sql"].toString();
        }
        openPane(baseline, draft, state["outlineOpen"].toBool(true));
    } catch (const std::exception &error) {
        emit errorOccurred("恢复片段草稿失败", QString::fromUtf8(error.what()));
    }
}

void QuerySnippetController::edit(const QString &profile, const QString &database, const QString &groupId,
                                  const QString &sql, const QString &id) {
    try {
        reload();
        if (database.isEmpty()) throw std::runtime_error("请先选择数据库，再保存查询片段");
        if (!id.isEmpty()) {
            if (const auto *snippet = library_.find(id)) openPane(*snippet, *snippet);
            return;
        }
        navidog::QuerySnippet baseline;
        baseline.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        baseline.profileId = profile;
        baseline.database = database;
        baseline.groupId = groupId;
        auto draft = baseline;
        draft.sql = sql;
        openPane(baseline, draft);
    } catch (const std::exception &error) {
        emit errorOccurred("查询片段操作失败", QString::fromUtf8(error.what()));
    }
}

void QuerySnippetController::save(QuerySnippetPane &pane) {
    auto snippet = pane.draft();
    try {
        navidog::updateQuerySnippets(path_, [&](auto &library) {
            auto found = std::find_if(library.snippets.begin(), library.snippets.end(),
                                      [&](const auto &s) { return s.id == snippet.id; });
            if (found == library.snippets.end()) {
                library.snippets << snippet;
            } else {
                if (!sameSnippetContent(*found, pane.baseline()))
                    throw std::runtime_error("片段已在其他标签修改，请重新打开片段后再保存");
                snippet.archived = found->archived;
                *found = snippet;
            }
        });
        pane.markSaved(snippet);
        reload();
    } catch (const std::exception &error) {
        pane.showSaveError(QString::fromUtf8(error.what()));
    }
}

QString QuerySnippetController::createGroup(const QString &profile, const QString &database, const QString &parent) {
    try {
        reload();
        navidog::ui::Dialog dialog(owner_);
        dialog.setObjectName("newSnippetGroupDialog");
        dialog.setWindowTitle("新建查询分组");
        auto *layout = new QVBoxLayout(&dialog);
        auto *fields = new QFormLayout;
        auto *name = new navidog::ui::TextInput;
        name->setObjectName("newSnippetGroupName");
        name->setMaxLength(140);
        fields->addRow("分组名称", name);
        auto *parents = new navidog::ui::ContextSelect(nullptr, navidog::ui::ContextSelect::View::Tree);
        parents->setObjectName("newSnippetGroupParent");
        parents->setSearchPlaceholder("搜索上级分组…");
        parents->addItem("顶级分组", QString{});
        const auto folderIcon = navidog::ui::quickActionIcon(navidog::ui::QuickActionIcon::Folder, false);
        for (const auto &candidate : library_.groups)
            if (candidate.profileId == profile && candidate.database == database &&
                library_.groupDepth(candidate.id) < 3)
                parents->addTreeItem(folderIcon, candidate.name, library_.groupPath(candidate.id), candidate.id,
                                     candidate.parentId);
        parents->setCurrentIndex(qMax(0, parents->findData(parent)));
        fields->addRow("上级分组", parents);
        layout->addLayout(fields);
        auto *error = new QLabel;
        error->setTextFormat(Qt::PlainText);
        error->setWordWrap(true);
        error->hide();
        layout->addWidget(error);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        auto *create = buttons->button(QDialogButtonBox::Ok);
        create->setText("创建分组");
        create->setProperty("primary", true);
        create->setEnabled(false);
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        layout->addWidget(buttons);
        connect(name, &QLineEdit::textChanged, &dialog, [create, error](const QString &text) {
            create->setEnabled(!text.trimmed().isEmpty());
            error->hide();
        });
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            const navidog::QuerySnippetGroup group{id, profile, database, parents->currentData().toString(),
                                                    name->text().trimmed()};
            try {
                navidog::updateQuerySnippets(path_, [&](auto &library) { library.groups << group; });
                reload();
                dialog.accept();
            } catch (const std::exception &e) {
                error->setText(QString::fromUtf8(e.what()));
                error->show();
            }
        });
        name->setFocus();
        return dialog.exec() == QDialog::Accepted ? id : QString{};
    } catch (const std::exception &e) {
        emit errorOccurred("新建分组失败", QString::fromUtf8(e.what()));
        return {};
    }
}

void QuerySnippetController::renameGroup(const QString &id) {
    try {
        reload();
        const auto found = std::find_if(library_.groups.cbegin(), library_.groups.cend(),
                                        [&](const auto &group) { return group.id == id; });
        if (found == library_.groups.cend()) return;
        bool ok = false;
        const auto name = QInputDialog::getText(owner_, "重命名查询分组", "名称", QLineEdit::Normal,
                                                found->name, &ok).trimmed();
        if (!ok) return;
        navidog::updateQuerySnippets(path_, [&](auto &library) {
            for (auto &group : library.groups)
                if (group.id == id) group.name = name;
        });
        reload();
    } catch (const std::exception &e) {
        emit errorOccurred("分组操作失败", QString::fromUtf8(e.what()));
    }
}
void QuerySnippetController::removeGroup(const QString &id) {
    if (id.isEmpty()) return;
    try {
        navidog::updateQuerySnippets(path_, [&](auto &library) {
            for (const auto &group : library.groups)
                if (group.parentId == id) throw std::runtime_error("请先移出下级分组");
            for (const auto &snippet : library.snippets)
                if (snippet.groupId == id) throw std::runtime_error("请先移出片段（包括已归档片段）");
            const auto workspace = QFileInfo(path_).absolutePath();
            for (const auto &file : library.files) {
                if (file.groupId != id) continue;
                const QDir folder(navidog::queryLibraryDirectory(workspace, file.profileId,
                                                                  file.database, file.schema));
                const QFileInfo entry(folder.filePath(file.fileName));
                if (entry.isFile() && !entry.isSymLink())
                    throw std::runtime_error("请先移出此分组中的查询文件");
            }
            library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
                [&](const auto &file) { return file.groupId == id; }), library.files.end());
            library.groups.erase(std::remove_if(library.groups.begin(), library.groups.end(),
                [&](const auto &group) { return group.id == id; }), library.groups.end());
        });
        reload();
    } catch (const std::exception &e) {
        emit errorOccurred("删除分组失败", QString::fromUtf8(e.what()));
    }
}
void QuerySnippetController::archive(const QString &id, bool value) {
    try {
        navidog::updateQuerySnippets(path_,[&](auto &library){ for (auto &s : library.snippets) if (s.id == id) s.archived = value; }); reload();
    } catch (const std::exception &e) {emit errorOccurred("归档操作失败",QString::fromUtf8(e.what()));}
}
void QuerySnippetController::archived(const QString &profile, const QString &database) {
    try {
        reload();
        navidog::ui::Dialog dialog(owner_); dialog.setObjectName("archivedSnippetsDialog"); dialog.setWindowTitle("已归档的查询片段"); dialog.resize(560,400);
        auto *layout = new QVBoxLayout(&dialog); auto *list = new QListWidget; layout->addWidget(list);
        const auto fill = [&] {list->clear(); for (const auto &s : library_.snippets) if (s.archived && s.profileId == profile && s.database == database) {
            auto *item = new QListWidgetItem(s.name,list); item->setData(Qt::UserRole,s.id); item->setToolTip(s.description);
        } if(list->count())list->setCurrentRow(0);}; fill();
        auto *tools = new QHBoxLayout; auto *restore = new navidog::ui::Button("恢复片段","restoreSnippet"); auto *openQuery = new navidog::ui::Button("新建查询","openArchivedSnippet");
        tools->addWidget(restore); tools->addWidget(openQuery); tools->addStretch(); layout->addLayout(tools);
        connect(restore,&QToolButton::clicked,&dialog,[&]{if(list->currentItem()){archive(list->currentItem()->data(Qt::UserRole).toString(),false);fill();}});
        connect(openQuery,&QToolButton::clicked,&dialog,[&]{if(list->currentItem())open(list->currentItem()->data(Qt::UserRole).toString());});
        dialog.exec();
    } catch(const std::exception &e){emit errorOccurred("读取归档失败",QString::fromUtf8(e.what()));}
}
void QuerySnippetController::open(const QString &id) {
    try {reload();if (const auto *s = library_.find(id)) emit queryRequested(s->sql,s->profileId,s->database);}
    catch(const std::exception &e){emit errorOccurred("打开片段失败",QString::fromUtf8(e.what()));}
}
void QuerySnippetController::exportSql(const QString &id) {
    try {
        reload(); const auto *s = library_.find(id); if(!s)return;
        const auto path = navidog::ui::chooseExportFile(owner_,"导出片段 SQL",{{},s->database,{}} ,"query-snippet","SQL 文件 (*.sql)");
        if(path.isEmpty())return;
        QSaveFile file(path);const auto bytes = s->sql.toUtf8();
        if(!file.open(QIODevice::WriteOnly) || file.write(bytes)!=bytes.size() || !file.commit())throw std::runtime_error(file.errorString().toStdString());
    }catch(const std::exception &e){emit errorOccurred("导出片段失败",QString::fromUtf8(e.what()));}
}
void QuerySnippetController::populate(QMenu &menu, navidog::NodeAction action, const QString &profile, const navidog::CatalogNode &node) {
    using A = navidog::NodeAction;
    const auto groupId = node.kind == "snippetGroup" ? node.key : QString{};
    switch(action) {
    case A::NewSnippet: menu.addAction("新建查询片段…",this,[this,profile,node,groupId]{edit(profile,node.database,groupId);}); break;
    case A::NewSnippetGroup: {
        auto *added = menu.addAction("新建子分组…",this,[this,profile,node,groupId]{createGroup(profile,node.database,groupId);});
        try {added->setEnabled(library_.groupDepth(groupId)<3);}catch(...){added->setEnabled(false);} break;
    }
    case A::RenameSnippetGroup:menu.addAction("重命名分组…",this,[this,groupId]{renameGroup(groupId);});break;
    case A::RemoveSnippetGroup:
        menu.addAction("删除空分组", this, [this, groupId] { removeGroup(groupId); });
        break;
    case A::EditSnippet:menu.addAction("编辑片段…",this,[this,profile,node,groupId]{edit(profile,node.database,{}, {},node.key);});break;
    case A::OpenSnippet:menu.addAction("新建查询（载入片段 SQL）",this,[this,profile,node,groupId]{open(node.key);});break;
    case A::ReferenceSnippet:menu.addAction("新建查询（引用片段）",this,[this,profile,node,groupId]{emit queryRequested("{{snippet: "+node.name+"}}",profile,node.database);});break;
    case A::ArchiveSnippet:menu.addAction("归档片段",this,[this,profile,node,groupId]{archive(node.key,true);});break;
    case A::ArchivedSnippets:menu.addAction("已归档片段…",this,[this,profile,node,groupId]{archived(profile,node.database);});break;
    case A::ExportSnippet:menu.addAction("导出 SQL…",this,[this,profile,node,groupId]{exportSql(node.key);});break;
    default:break;
    }
}

QString expandStoredQuerySnippets(const QString &path, const QString &profile, const QString &database, const QString &sql) {
    return navidog::expandQuerySnippets(navidog::loadQuerySnippets(path),profile,database,sql,
        [&](const QString &name){return savedQuery(path,profile,database,name);});
}
