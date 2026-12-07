#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include <QString>
#include <functional>
class QWidget;
class SqlEditor;
void setSqlPreviewFormattingPath(QWidget &, const QString &settingsPath);
void formatEditorAsync(SqlEditor *, quesail::sql::compiler::Dialect,
                       const QString &globalConfig, const QString &scriptPath,
                       std::function<bool()> contextStillCurrent,
                       std::function<void(const QString &)> finished);
