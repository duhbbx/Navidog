#include "workspace_session_store.hpp"
#include "workspace_pane.hpp"
#include "workspace_tabs.hpp"
#include "query_pane.hpp"
#include "quesail/local_store.hpp"

#include <QDir>
#include <QFile>
#include <QSet>
#include <QUuid>
#include <QJsonDocument>
#include <QMainWindow>
#include <QSplitter>
#include <QTabWidget>
#include <QThread>
#include <QEventLoop>
#include <memory>

namespace {
constexpr auto sessionKey = "workspace-session";

QByteArray decodeState(const QJsonObject &data, const char *key, int limit) {
    const auto encoded = data[key].toString();
    return encoded.size() <= limit ? QByteArray::fromBase64(encoded.toLatin1()) : QByteArray{};
}
} // namespace

WorkspaceSessionStore::WorkspaceSessionStore(const QString &dataDirectory)
    : path_(quesail::localStorePath(dataDirectory)),
      legacyPath_(QDir(dataDirectory).filePath("session.json")) {}

std::optional<WorkspaceSession> WorkspaceSessionStore::load() const {
    const auto bytes = quesail::localDocument(path_, sessionKey, legacyPath_);
    if (!bytes)
        return {};
    const auto data = QJsonDocument::fromJson(*bytes).object();
    WorkspaceSession session;
    if (data["queries"].isArray())
        session.tabs = data["queries"].toArray();
    session.activeTab = data["active"].toInt(0);
    session.geometry = decodeState(data, "windowGeometry", 8192);
    session.splitterState = decodeState(data, "workspaceSplitter", 4096);
    session.sidebarVisible = data["sidebarVisible"].toBool(true);
    return session;
}

QString WorkspaceSessionStore::sqlDraftPath(const QString &id) const {
    const QUuid uuid(id);
    if (uuid.isNull() || uuid.toString(QUuid::WithoutBraces) != id)
        return {};
    return QDir(QFileInfo(path_).absolutePath()).filePath("workspace-sql-drafts/" + id + ".sql");
}

void WorkspaceSessionStore::save(const QMainWindow &window, const QTabWidget &tabs,
                                  bool sidebarVisible) const {
    QJsonArray saved;
    QHash<QString, QString> newDrafts;
    QSet<QString> retained;
    int active = 0;
    const auto* workspaceTabs = qobject_cast<const quesail::ui::WorkspaceTabs*>(&tabs);
    for (int i = 0; i < tabs.count(); ++i) {
        const auto *pane = dynamic_cast<const WorkspacePane *>(tabs.widget(i));
        if (!pane)
            continue;
        auto state = pane->sessionState();
        const auto savedDraft = state["draft"].toString();
        if (auto *query = dynamic_cast<const QueryPane *>(pane);
            query && query->needsExternalDraft() &&
            (savedDraft.isEmpty() || !QFileInfo(sqlDraftPath(savedDraft)).isFile())) {
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            newDrafts.insert(sqlDraftPath(id), query->editor->toPlainText());
            state["draft"] = id;
        }
        const auto draft = state["draft"].toString();
        if (!draft.isEmpty())
            retained.insert(draft);
        state["title"] = workspaceTabs ? workspaceTabs->tabText(i) : tabs.tabText(i);
        if (workspaceTabs) {
            state["tabPinned"] = workspaceTabs->isPinned(i);
            state["tabLastUsed"] = QString::number(workspaceTabs->lastUsed(i));
        }
        if (i == tabs.currentIndex())
            active = saved.size();
        saved.append(state);
    }
    QJsonObject document{
        {"version", 4},
        {"queries", saved},
        {"active", active},
        {"windowGeometry", QString::fromLatin1(window.saveGeometry().toBase64())},
        {"sidebarVisible", sidebarVisible}};
    if (auto *splitter = window.findChild<QSplitter *>("workspaceSplitter"))
        document["workspaceSplitter"] = QString::fromLatin1(splitter->saveState().toBase64());

    runWorkspaceDiskWrite([&, document = std::move(document)] {
        QStringList created;
        try {
            const auto previous = load();
            for (auto draft = newDrafts.cbegin(); draft != newDrafts.cend(); ++draft) {
                if (!QDir().mkpath(QFileInfo(draft.key()).absolutePath()))
                    throw std::runtime_error("无法创建 SQL 草稿目录");
                quesail::writeScriptDocument({}, draft.key(), draft.value(), false,
                                             quesail::editableScriptBytes * 2);
                created.append(draft.key());
            }
            quesail::LocalStore store(path_);
            store.putDocument(sessionKey, QJsonDocument(document).toJson(QJsonDocument::Compact));
            if (previous && previous->tabs)
                for (const auto &tab : *previous->tabs) {
                    const auto id = tab.toObject()["draft"].toString();
                    if (!id.isEmpty() && !retained.contains(id))
                        QFile::remove(sqlDraftPath(id));
                }
        } catch (...) {
            for (const auto &path : created)
                QFile::remove(path);
            throw;
        }
    });
}

void runWorkspaceDiskWrite(const std::function<void()> &write) {
    std::exception_ptr failure;
    std::unique_ptr<QThread> writer(QThread::create([&] {
        try {
            write();
        } catch (...) {
            failure = std::current_exception();
        }
    }));
    QEventLoop saving;
    QObject::connect(writer.get(), &QThread::finished, &saving, &QEventLoop::quit);
    writer->start();
    saving.exec(QEventLoop::ExcludeUserInputEvents);
    writer->wait();
    if (failure)
        std::rethrow_exception(failure);
}
