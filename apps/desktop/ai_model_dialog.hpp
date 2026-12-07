#pragma once
#include "quesail/ai_profiles.hpp"
#include <QHash>

class QWidget;
bool showAiModelDialog(QWidget *parent, const QString &workspace, quesail::AiProfileCatalog &catalog,
                       QHash<QString, quesail::AiProfileSecrets> &sessionSecrets);
QString aiSessionSecretKey(const quesail::AiProfile &profile);
