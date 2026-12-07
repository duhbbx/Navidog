#pragma once

#include "quesail/types.hpp"
#include <functional>

class QWidget;
namespace quesail { class QueryService; }

enum class RedisToolsPage { Diagnostics, DatabaseProperties, DatabaseExport };

void openRedisTools(QWidget *parent, quesail::QueryService &, const QString &profileId, const QString &title,
                    const QString &database, bool readOnly, QVector<QByteArray> keys,
                    std::function<std::optional<quesail::ConnectionProfile>()> resolve,
                    RedisToolsPage page=RedisToolsPage::Diagnostics);
