#include "query_snippet_controller.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "navidog/node_actions.hpp"
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QTimer>
#include <QUuid>
#include <algorithm>

namespace {
QString savedQuery(const QString &path, const QString &profile, const QString &database, const QString &name) {
    if (name.contains(QRegularExpression("[\\\\/:*?\"<>|\\x00-\\x1f]")) || name.startsWith('.') || name.size() > 140)
        throw std::runtime_error("查询库引用名称无效");
    const auto scope = QJsonDocument(QJsonArray{profile,database,QString{}}).toJson(QJsonDocument::Compact);
    const auto key = QCryptographicHash::hash(scope,QCryptographicHash::Sha256).toHex();
    const QDir folder(QFileInfo(path).absoluteDir().filePath("queries/" + QString::fromLatin1(key)));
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
}
void QuerySnippetController::refreshCompletions() {
    panes_.erase(std::remove_if(panes_.begin(),panes_.end(),[](const auto &p){return !p;}),panes_.end());
    for (const auto &pane : panes_) {
        QVector<QPair<QString,QString>> candidates;
        for (const auto &s : library_.snippets)
            if (!s.archived && s.profileId == pane->profileId && s.database == pane->database)
                candidates << qMakePair(s.name,s.description);
        pane->editor->setSnippetCompletions(std::move(candidates));
    }
}
void QuerySnippetController::bind(QueryPane &pane) {
    panes_ << &pane;
    pane.editor->setProperty("querySnippetActions",true);
    connect(pane.editor,&SqlEditor::saveSnippetRequested,this,[this,&pane] {
        if (!navidog::isMySqlFamily(pane.editor->databaseKind())) {
            emit errorOccurred("无法保存片段","请切换到 MySQL 系列数据库的查询标签。"); return;
        }
        const auto cursor = pane.editor->textCursor();
        if (!cursor.hasSelection() || !pane.editor->hasBoundedSqlSelection()) return;
        edit(pane.profileId,pane.database,{},pane.editor->selectedSqlOrAll());
    });
    connect(pane.editor,&SqlEditor::insertSnippetRequested,this,[this,&pane] {
        refreshCompletions();
        navidog::ui::Dialog dialog(owner_);
        dialog.setObjectName("insertSnippetDialog"); dialog.setWindowTitle("插入片段引用"); dialog.resize(540,420);
        auto *layout = new QVBoxLayout(&dialog);
        auto *filter = new navidog::ui::TextInput;
        filter->setPlaceholderText("搜索名称或描述"); layout->addWidget(filter);
        auto *list = new QListWidget; layout->addWidget(list);
        const auto fill = [&] {
            list->clear();
            for (const auto &s : library_.snippets) if (!s.archived && s.profileId == pane.profileId && s.database == pane.database &&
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
        if (dialog.exec() == QDialog::Accepted && list->currentItem())
            pane.editor->insertPlainText("{{snippet: " + list->currentItem()->data(Qt::UserRole).toString() + "}}");
    });
    connect(&pane,&QueryPane::contextChangeRequested,this,[this]{QTimer::singleShot(0,this,[this]{refreshCompletions();});});
    refreshCompletions();
}
QString QuerySnippetController::expand(const QString &profile, const QString &database, const QString &sql) const {
    // Read at execution time, so every query sees the latest persisted edit.
    return expandStoredQuerySnippets(path_,profile,database,sql);
}
namespace {
bool sameSnippetContent(const navidog::QuerySnippet &a, const navidog::QuerySnippet &b) {
    return a.name == b.name && a.description == b.description && a.groupId == b.groupId && a.sql == b.sql;
}
}

QuerySnippetPane::QuerySnippetPane(navidog::QuerySnippet baseline, const navidog::QuerySnippet &draft,
                                   const navidog::QuerySnippetLibrary &library)
    : baseline_(std::move(baseline)), name_(new navidog::ui::TextInput(this)),
      description_(new navidog::ui::TextInput(this)), groups_(new navidog::ui::Select(this)),
      editor_(new SqlEditor(this)), feedback_(new QLabel(this)) {
    profileId = baseline_.profileId;
    database = baseline_.database;
    setObjectName("querySnippetPane");
    auto *layout = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    auto *context = new QLabel(database, this);
    context->setTextFormat(Qt::PlainText);
    form->addRow("数据库", context);
    name_->setObjectName("snippetName");
    name_->setMaxLength(140);
    name_->setText(draft.name);
    name_->setReadOnly(!baseline_.name.isEmpty());
    name_->setToolTip("片段名称在工作区内唯一，保存后用于 SQL 引用");
    description_->setObjectName("snippetDescription");
    description_->setMaxLength(4000);
    description_->setText(draft.description);
    groups_->setObjectName("snippetGroup");
    updateGroups(library);
    if (!draft.groupId.isEmpty() && groups_->findData(draft.groupId) < 0)
        groups_->addItem("分组已移除，请重新选择", draft.groupId);
    groups_->setCurrentIndex(qMax(0, groups_->findData(draft.groupId)));
    form->addRow("名称", name_);
    form->addRow("描述（可选）", description_);
    form->addRow("分组", groups_);
    layout->addLayout(form);
    auto *hint = new QLabel("可保存部分 SQL。片段引用 {{snippet: 名称}}，参数 {{param}}，查询库引用 {{query: 名称}}。", this);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    editor_->setObjectName("snippetSql");
    editor_->setDiagnosticContext(navidog::DatabaseKind::MySQL, database);
    editor_->setPlainText(draft.sql);
    layout->addWidget(editor_, 1);
    feedback_->setObjectName("snippetSaveError");
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setWordWrap(true);
    auto *footer = new QHBoxLayout;
    footer->addWidget(feedback_, 1);
    auto *save = new navidog::ui::PushButton("保存片段", this);
    save->setObjectName("saveSnippetPane");
    footer->addWidget(save);
    layout->addLayout(footer);
    connect(save, &QPushButton::clicked, this, &QuerySnippetPane::saveRequested);
    const auto update = [this] { feedback_->clear(); emit changed(); };
    connect(name_, &QLineEdit::textChanged, this, update);
    connect(description_, &QLineEdit::textChanged, this, update);
    connect(groups_, qOverload<int>(&QComboBox::currentIndexChanged), this, update);
    connect(editor_, &SqlEditor::textChanged, this, update);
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
                      {"id", snippet.id}, {"groupId", snippet.groupId}};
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
    for (const auto &group : library.groups)
        if (group.profileId == profileId && group.database == database)
            groups_->addItem(library.groupPath(group.id), group.id);
    if (!selected.isEmpty() && groups_->findData(selected) < 0)
        groups_->addItem("分组已移除，请重新选择", selected);
    groups_->setCurrentIndex(qMax(0, groups_->findData(selected)));
}

void QuerySnippetPane::showSaveError(const QString &message) { feedback_->setText(message); }

void QuerySnippetPane::markSaved(navidog::QuerySnippet snippet) {
    baseline_ = std::move(snippet);
    name_->setReadOnly(true);
    feedback_->setText("片段已保存");
    emit changed();
}

void QuerySnippetPane::focusEditor() {
    if (name_->isReadOnly()) editor_->setFocus();
    else name_->setFocus();
}

void QuerySnippetController::openPane(navidog::QuerySnippet baseline, const navidog::QuerySnippet &draft) {
    for (auto *pane : owner_->findChildren<QuerySnippetPane *>())
        if (pane->baseline().id == baseline.id && !pane->property("closingWorkspace").toBool()) {
            emit paneRequested(pane);
            return;
        }
    auto *pane = new QuerySnippetPane(std::move(baseline), draft, library_);
    connect(pane, &QuerySnippetPane::saveRequested, this, [this, pane] { save(*pane); });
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
        openPane(baseline, draft);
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

void QuerySnippetController::group(const QString &profile, const QString &database, const QString &parent, bool rename) {
    try {
        reload();
        QString initial;
        if (rename) for (const auto &g : library_.groups) if (g.id == parent) initial = g.name;
        bool ok = false;
        const auto name = QInputDialog::getText(owner_,rename?"重命名片段分组":"新建片段分组","名称（最多三级分组）",QLineEdit::Normal,initial,&ok).trimmed();
        if (!ok) return;
        navidog::updateQuerySnippets(path_,[&](auto &library) {
            if (rename) { for (auto &g : library.groups) if (g.id == parent) g.name = name; }
            else library.groups << navidog::QuerySnippetGroup{QUuid::createUuid().toString(QUuid::WithoutBraces),profile,database,parent,name};
        }); reload();
    } catch (const std::exception &e) {emit errorOccurred("分组操作失败",QString::fromUtf8(e.what()));}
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
        auto *added = menu.addAction("新建子分组…",this,[this,profile,node,groupId]{group(profile,node.database,groupId,false);});
        try {added->setEnabled(library_.groupDepth(groupId)<3);}catch(...){added->setEnabled(false);} break;
    }
    case A::RenameSnippetGroup:menu.addAction("重命名分组…",this,[this,profile,node,groupId]{group(profile,node.database,node.key,true);});break;
    case A::RemoveSnippetGroup:menu.addAction("删除空分组",this,[this,profile,node,groupId]{
        try {navidog::updateQuerySnippets(path_,[&](auto &library){
            for(const auto &g:library.groups)if(g.parentId==node.key)throw std::runtime_error("请先移出子分组");
            for(const auto &s:library.snippets)if(s.groupId==node.key)throw std::runtime_error("请先移出片段（包括已归档片段）");
            library.groups.erase(std::remove_if(library.groups.begin(),library.groups.end(),[&](const auto &g){return g.id==node.key;}),library.groups.end());
        });reload();}catch(const std::exception &e){emit errorOccurred("删除分组失败",QString::fromUtf8(e.what()));}
    });break;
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
