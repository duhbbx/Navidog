#include "quesail/query_snippets.hpp"
#include "quesail/sql.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QHash>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto documentKey = "query-snippets";
[[noreturn]] void fail(const QString &message) { throw std::runtime_error(message.toStdString()); }
QString canonical(const QString &name) { return name.normalized(QString::NormalizationForm_C).toCaseFolded(); }
bool validName(const QString &name) {
    return !name.isEmpty() && name == name.trimmed() && name.size() <= 140 &&
        !name.contains(QRegularExpression("[{}\\x00-\\x1f\\x7f]"));
}
QuerySnippetLibrary decode(const std::optional<QByteArray> &bytes) {
    QuerySnippetLibrary library;
    if (!bytes) return library;
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(*bytes, &error);
    const auto object = document.object();
    if (error.error != QJsonParseError::NoError || !document.isObject() ||
        object["version"].toInt() != 1 || !object["groups"].isArray() || !object["snippets"].isArray())
        fail("查询片段库格式无效，未覆盖原数据");
    for (const auto &value : object["groups"].toArray()) {
        const auto g = value.toObject();
        library.groups << QuerySnippetGroup{g["id"].toString(),g["profileId"].toString(),g["database"].toString(),
            g["parentId"].toString(),g["name"].toString()};
    }
    for (const auto &value : object["snippets"].toArray()) {
        const auto s = value.toObject();
        library.snippets << QuerySnippet{s["id"].toString(),s["profileId"].toString(),s["database"].toString(),
            s["groupId"].toString(),s["name"].toString(),s["description"].toString(),s["sql"].toString(),s["archived"].toBool()};
    }
    const auto files = object["files"];
    if (!files.isUndefined() && !files.isArray())
        fail("查询文件分组格式无效，未覆盖原数据");
    for (const auto &value : files.toArray()) {
        const auto file = value.toObject();
        library.files << QueryFileGroup{file["profileId"].toString(), file["database"].toString(),
            file["schema"].toString(), file["fileName"].toString(), file["groupId"].toString()};
    }
    library.validate();
    return library;
}
QByteArray encode(const QuerySnippetLibrary &library) {
    QJsonArray groups, snippets, files;
    for (const auto &g : library.groups) groups << QJsonObject{{"id",g.id},{"profileId",g.profileId},
        {"database",g.database},{"parentId",g.parentId},{"name",g.name}};
    for (const auto &s : library.snippets) snippets << QJsonObject{{"id",s.id},{"profileId",s.profileId},
        {"database",s.database},{"groupId",s.groupId},{"name",s.name},{"description",s.description},
        {"sql",s.sql},{"archived",s.archived}};
    for (const auto &file : library.files)
        files << QJsonObject{{"profileId",file.profileId},{"database",file.database},{"schema",file.schema},
                            {"fileName",file.fileName},{"groupId",file.groupId}};
    return QJsonDocument(QJsonObject{{"version",1},{"groups",groups},{"snippets",snippets},{"files",files}})
        .toJson(QJsonDocument::Compact);
}
}
const QuerySnippet *QuerySnippetLibrary::find(const QString &id) const {
    for (const auto &s : snippets) if (s.id == id) return &s;
    return nullptr;
}
int QuerySnippetLibrary::groupDepth(const QString &id) const {
    QString next = id;
    QSet<QString> visited;
    while (!next.isEmpty()) {
        if (visited.contains(next)) fail("查询片段分组存在循环");
        visited.insert(next);
        const auto g = std::find_if(groups.cbegin(),groups.cend(),[&](const auto &g){return g.id == next;});
        if (g == groups.cend()) fail("查询片段分组不存在");
        next = g->parentId;
        if (visited.size() > 3) fail("查询片段最多支持三级分组");
    }
    return visited.size();
}
QString QuerySnippetLibrary::groupPath(const QString &id) const {
    groupDepth(id);
    QStringList parts;
    auto next = id;
    while (!next.isEmpty()) {
        const auto g = std::find_if(groups.cbegin(),groups.cend(),[&](const auto &g){return g.id == next;});
        parts.prepend(g->name);
        next = g->parentId;
    }
    return parts.join(" / ");
}
void QuerySnippetLibrary::validate() const {
    if (groups.size() > 2000 || snippets.size() > 5000) fail("查询片段库已超过数量上限");
    QSet<QString> ids, names;
    QHash<QString, const QuerySnippetGroup*> groupsById;
    for (const auto &g : groups) {
        if (g.id.isEmpty() || g.profileId.isEmpty() || !validName(g.name) || ids.contains(g.id))
            fail("查询片段分组信息无效");
        ids.insert(g.id);
        groupsById.insert(g.id, &g);
        groupDepth(g.id);
        for (const auto &other : groups) {
            if (other.id == g.id) continue;
            if (other.id == g.parentId && (other.profileId != g.profileId || other.database != g.database))
                fail("不能跨数据库设置父分组");
            if (other.profileId == g.profileId && other.database == g.database && other.parentId == g.parentId &&
                canonical(other.name) == canonical(g.name)) fail("同一目录下的分组名称不能重复");
        }
    }
    for (const auto &s : snippets) {
        if (s.id.isEmpty() || s.profileId.isEmpty() || s.database.isEmpty() || ids.contains(s.id) || !validName(s.name))
            fail("查询片段名称或数据库信息无效");
        ids.insert(s.id);
        if (names.contains(canonical(s.name))) fail("片段名称必须唯一，已归档的名称也不能重复使用");
        names.insert(canonical(s.name));
        if (s.sql.trimmed().isEmpty() || s.sql.toUtf8().size() > 256 * 1024 || s.description.size() > 4000)
            fail("片段 SQL 不能为空且最多 256 KiB，描述最多 4000 字符");
        if (!s.groupId.isEmpty()) {
            const auto g = std::find_if(groups.cbegin(),groups.cend(),[&](const auto &g){return g.id == s.groupId;});
            if (g == groups.cend() || g->profileId != s.profileId || g->database != s.database)
                fail("片段所属分组无效");
        }
    }
    if (files.size() > 10000) fail("已分组的查询文件超过数量上限");
    QSet<QString> fileKeys;
    QHash<QString, const QuerySnippetGroup*> byId;
    for (const auto &group : groups) byId.insert(group.id, &group);
    for (const auto &file : files) {
        const auto* group = byId.value(file.groupId);
        const auto key = queryLibraryDirectory({}, file.profileId, file.database, file.schema) + '/' + file.fileName;
        if (!group || group->profileId != file.profileId || group->database != file.database ||
            fileKeys.contains(key) || !file.fileName.endsWith(".sql", Qt::CaseInsensitive) ||
            file.fileName.startsWith('.') || file.fileName.contains('/') ||
            file.fileName.contains(QChar(92)) || file.fileName.contains(QChar::Null))
            fail("查询文件所属分组或文件名无效");
        fileKeys.insert(key);
    }
}
QString queryLibraryDirectory(const QString &workspace, const QString &profile,
                              const QString &database, const QString &schema) {
    const auto scope = QJsonDocument(QJsonArray{profile, database, schema}).toJson(QJsonDocument::Compact);
    const auto key = QCryptographicHash::hash(scope, QCryptographicHash::Sha256).toHex();
    return QDir(workspace).filePath("queries/" + QString::fromLatin1(key));
}
QuerySnippetLibrary loadQuerySnippets(const QString &path) { return decode(LocalStore(path).document(documentKey)); }
void updateQuerySnippets(const QString &path, const std::function<void(QuerySnippetLibrary &)> &change) {
    LocalStore store(path);
    store.transaction([&] {
        auto library = decode(store.document(documentKey));
        const auto previous = library.snippets;
        change(library);
        library.validate();
        for (const auto &old : previous) {
            const auto *current = library.find(old.id);
            if (!current) fail("查询片段只能归档，不能永久删除");
            if (current->name != old.name || current->profileId != old.profileId || current->database != old.database)
                fail("片段名称及所属数据库创建后保持不变，以保护已有引用");
        }
        // Validate the entire dependency graph so editing a dependency cannot introduce a cycle.
        for (const auto &s : library.snippets) expandQuerySnippets(library,s.profileId,s.database,s.sql,
            [](const QString &) { return QString("SELECT 1"); });
        store.putDocument(documentKey,encode(library));
    });
}
QString expandQuerySnippets(const QuerySnippetLibrary &library, const QString &profile,
                           const QString &database, const QString &sql, const SavedQueryResolver &queries) {
    QSet<QString> stack;
    int references = 0;
    std::function<QByteArray(const QString &,int)> expand = [&](const QString &input,int depth) -> QByteArray {
        if (depth > 32 || input.toUtf8().size() > 1024 * 1024) fail("片段嵌套过深或 SQL 超过 1 MiB");
        const auto bytes = input.toUtf8();
        const auto tokens = sql::lex(std::string_view(bytes.constData(),bytes.size()),sql::Dialect::MySQL).tokens;
        QByteArray output;
        int previous = 0;
        for (const auto &token : tokens) {
            const int start = int(token.begin);
            if (start < previous || token.kind != sql::TokenKind::Symbol || bytes.mid(start,2) != "{{") continue;
            const int end = bytes.indexOf("}}",start+2);
            if (end < 0) fail("模板引用缺少结束符 }}");
            const auto body = QString::fromUtf8(bytes.mid(start+2,end-start-2)).trimmed();
            const auto colon = body.indexOf(':');
            if (colon < 0) continue; // {{param}} is handled by the existing bound-parameter pipeline.
            const auto type = body.left(colon).trimmed();
            const auto name = body.mid(colon+1).trimmed();
            if (type != "snippet" && type != "query") fail("未知引用类型：" + type);
            if (!validName(name)) fail("引用名称无效");
            if (++references > 1024) fail("片段引用次数超过 1024");
            const auto key = type + ':' + canonical(name);
            if (stack.contains(key)) fail("检测到循环引用：" + (QStringList(stack.values()).join(" → ")) + " → " + name);
            QString replacement;
            if (type == "snippet") {
                const auto s = std::find_if(library.snippets.cbegin(),library.snippets.cend(),[&](const auto &s){
                    return canonical(s.name) == canonical(name) && s.profileId == profile && s.database == database;
                });
                if (s == library.snippets.cend()) fail("当前数据库中找不到片段：" + name);
                replacement = s->sql;
            } else {
                if (!queries) fail("当前上下文不支持查询库引用：" + name);
                replacement = queries(name);
            }
            stack.insert(key);
            output += bytes.mid(previous,start-previous);
            output += '\n' + expand(replacement,depth+1) + '\n';
            stack.remove(key);
            previous = end+2;
            if (output.size() > 1024 * 1024) fail("展开后的 SQL 超过 1 MiB");
        }
        output += bytes.mid(previous);
        if (output.size() > 1024 * 1024) fail("展开后的 SQL 超过 1 MiB");
        return output;
    };
    return QString::fromUtf8(expand(sql,0));
}
}
