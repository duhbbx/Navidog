#pragma once
#include "quesail/ai_profiles.hpp"
#include <QHash>
#include <functional>

class QIcon;
class QWidget;
QWidget *createAiModelsPage(const QString &workspace, QHash<QString, quesail::AiProfileSecrets> &sessionSecrets,
                            std::function<bool()> &save);
QString aiSessionSecretKey(const quesail::AiProfile &profile);
QIcon aiProfileProviderIcon(const quesail::AiProfile &profile);
QString aiProfileProviderLabel(const quesail::AiProfile &profile);

void reloadAiModelsPage(QWidget *page);
void endAiModelsSession(QWidget *page);
