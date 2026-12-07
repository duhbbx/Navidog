#include "quesail/ai_skills.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {
const qint64 maxSkillBytes = 128 * 1024;
constexpr int maxCatalog = 64;

QString skillText(const QString &directory, const QString &file) {
    const QFileInfo root(directory);
    const QFileInfo candidate(file);
    if (!root.isDir() || !candidate.isFile() || candidate.isSymLink() ||
        candidate.canonicalPath() != root.canonicalFilePath() ||
        candidate.size() <= 0 || candidate.size() > maxSkillBytes)
        return {};
    QFile source(candidate.canonicalFilePath());
    if (!source.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = source.read(maxSkillBytes + 1);
    if (bytes.size() > maxSkillBytes || bytes.contains('\0'))
        return {};
    const auto text = QString::fromUtf8(bytes);
    return text.toUtf8() == bytes ? text : QString();
}

QString field(const QString &header, const QString &name, int limit) {
    const QRegularExpression expression("(?m)^" + name + R"(:[ \t]*(.+)$)");
    auto value = expression.match(header).captured(1).trimmed();
    if (value.startsWith('>') || value.startsWith('|')) {
        const QRegularExpression block("(?m)^" + name + R"(:[^\n]*\n((?:[ \t]+[^\n]+\n?)+))");
        value = block.match(header).captured(1).simplified();
    }
    if ((value.startsWith('"') && value.endsWith('"')) ||
        (value.startsWith('\'') && value.endsWith('\'')))
        value = value.mid(1, value.size() - 2);
    return value.left(limit);
}
}

QStringList defaultAiSkillRoots(const QString &additional) {
    QStringList roots;
    if (!additional.isEmpty())
        roots.append(additional);
    roots.append(QDir(QDir::homePath()).filePath(".agents/skills"));
    return roots;
}

QVector<AiSkill> discoverAiSkills(const QStringList &roots) {
    QVector<AiSkill> skills;
    QSet<QString> seen;
    for (const auto &directory : roots) {
        const auto root = QFileInfo(directory).canonicalFilePath();
        if (root.isEmpty())
            continue;
        const auto subfolders = QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                                                        QDir::Name | QDir::IgnoreCase);
        for (const auto &folder : subfolders) {
            const auto canonical = folder.canonicalFilePath();
            const auto file = QDir(canonical).filePath("SKILL.md");
            const auto text = skillText(canonical, file);
            if (text.isEmpty() || seen.contains(canonical))
                continue;
            static const QRegularExpression frontmatter(R"(\A---\r?\n([\s\S]{1,8192}?)\r?\n---(?:\r?\n|$))");
            const auto header = frontmatter.match(text).captured(1);
            const auto name = field(header, "name", 64);
            const auto description = field(header, "description", 500);
            if (name.isEmpty() || description.isEmpty())
                continue;
            seen.insert(canonical);
            const auto id = QString::fromLatin1(QCryptographicHash::hash(canonical.toUtf8(),
                QCryptographicHash::Sha256).toHex().left(24));
            skills.push_back({id, name, description, canonical, file});
            if (skills.size() == maxCatalog)
                return skills;
        }
    }
    return skills;
}

QString readAiSkill(const AiSkill &skill) {
    return skillText(skill.directory, skill.file);
}

QString readAiSkillFile(const AiSkill &skill, const QString &relative) {
    if (relative.isEmpty() || relative.size() > 256 || QDir::isAbsolutePath(relative) ||
        relative.contains(QChar(92)) || relative.contains(QChar::Null) ||
        QDir::cleanPath(relative).startsWith("../") || relative == "..")
        return {};
    const auto candidate = QFileInfo(QDir(skill.directory).filePath(relative));
    const auto actual = candidate.canonicalFilePath();
    if (actual.isEmpty() || !actual.startsWith(skill.directory + '/') || candidate.isSymLink())
        return {};
    if (!QStringList{"md", "txt", "sql", "json", "yaml", "yml", "toml", "csv"}.contains(candidate.suffix().toLower()))
        return {};
    return skillText(candidate.canonicalPath(), actual).left(12000);
}

QJsonArray aiSkillCatalog(const QVector<AiSkill> &skills) {
    QJsonArray result;
    for (const auto &skill : skills)
        result.append(QJsonObject{{"id", skill.id}, {"name", skill.name}, {"description", skill.description}});
    return result;
}
}
