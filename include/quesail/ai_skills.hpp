#pragma once
#include <QJsonArray>
#include <QStringList>
#include <QVector>

namespace quesail {
struct AiSkill {
    QString id, name, description, directory, file;
};

QVector<AiSkill> discoverAiSkills(const QStringList &roots);
QString readAiSkill(const AiSkill &skill);
QString readAiSkillFile(const AiSkill &skill, const QString &relative);
QStringList defaultAiSkillRoots(const QString &additional = {});
QJsonArray aiSkillCatalog(const QVector<AiSkill> &skills);
}
