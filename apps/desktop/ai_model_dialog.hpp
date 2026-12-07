#pragma once
#include "quesail/ai_profiles.hpp"
#include <QHash>
#include <functional>

class QWidget;
QWidget *createAiModelsPage(const QString &workspace, QHash<QString, quesail::AiProfileSecrets> &sessionSecrets,
                            std::function<bool()> &save);
QString aiSessionSecretKey(const quesail::AiProfile &profile);
QString aiProfileProviderLabel(const quesail::AiProfile &profile);
