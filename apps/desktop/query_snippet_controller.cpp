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
#include <QMessageBox>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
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
void QuerySnippetController::edit(const QString &profile, const QString &database, const QString &groupId,
                                  const QString &sql, const QString &id) {
    try {
        reload();
        if (database.isEmpty()) throw std::runtime_error("请先选择数据库，再保存查询片段");
        navidog::QuerySnippet snippet;
        if (!id.isEmpty()) {
            const auto *found = library_.find(id); if (!found) return; snippet = *found;
        } else {
            snippet.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            snippet.profileId = profile; snippet.database = database; snippet.groupId = groupId; snippet.sql = sql;
        }
        navigation_.setDialogOpen(true);
        const auto unlock = qScopeGuard([&]{navigation_.setDialogOpen(false);});
        navidog::ui::Dialog dialog(owner_);
        dialog.setObjectName("querySnippetDialog"); dialog.setWindowTitle(id.isEmpty()?"另存为查询片段":"编辑查询片段"); dialog.resize(800,620);
        auto *layout = new QVBoxLayout(&dialog);
        auto *form = new QFormLayout;
        auto *name = new navidog::ui::TextInput; name->setObjectName("snippetName"); name->setMaxLength(140); name->setText(snippet.name);
        // Names form the public reference API. Keep them stable for saved SQL.
        name->setReadOnly(!id.isEmpty());
        if (!id.isEmpty()) name->setToolTip("名称用于已有查询引用，创建后保持不变");
        auto *description = new navidog::ui::TextInput; description->setObjectName("snippetDescription"); description->setMaxLength(4000); description->setText(snippet.description);
        auto *groups = new navidog::ui::Select; groups->setObjectName("snippetGroup"); groups->addItem("未分组",QString{});
        for (const auto &g : library_.groups) if (g.profileId == profile && g.database == database)
            groups->addItem(library_.groupPath(g.id),g.id);
        groups->setCurrentIndex(qMax(0,groups->findData(snippet.groupId)));
        form->addRow("名称（工作区唯一）",name); form->addRow("描述（可选）",description); form->addRow("分组",groups); layout->addLayout(form);
        auto *hint = new QLabel("可保存部分 SQL。引用：{{snippet: 名称}}；参数：{{param}}；查询库：{{query: 名称}}。\n修改会影响所有引用，请先用“新建查询”测试。名称创建后保持不变。",&dialog);
        hint->setWordWrap(true); layout->addWidget(hint);
        auto *editor = new SqlEditor; editor->setObjectName("snippetSql"); editor->setDiagnosticContext(navidog::DatabaseKind::MySQL,database); editor->setPlainText(snippet.sql); layout->addWidget(editor,1);
        auto *error = new QLabel; error->setObjectName("snippetSaveError"); error->setWordWrap(true); error->setTextFormat(Qt::PlainText); layout->addWidget(error);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Save)->setText("保存片段"); buttons->button(QDialogButtonBox::Cancel)->setText("取消"); layout->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
            snippet.name = name->text().trimmed(); snippet.description = description->text(); snippet.groupId = groups->currentData().toString(); snippet.sql = editor->textSnapshot();
            try {
                navidog::updateQuerySnippets(path_,[&](auto &library) {
                    auto found = std::find_if(library.snippets.begin(),library.snippets.end(),[&](const auto &s){return s.id == snippet.id;});
                    if (found == library.snippets.end()) library.snippets << snippet; else *found = snippet;
                });
                dialog.accept();
            } catch (const std::exception &e) {error->setText(QString::fromUtf8(e.what()));}
        });
        if (dialog.exec() == QDialog::Accepted) reload();
    } catch (const std::exception &e) { emit errorOccurred("查询片段操作失败",QString::fromUtf8(e.what())); }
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
