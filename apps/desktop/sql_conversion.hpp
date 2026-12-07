#pragma once
#include "export_paths.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include <QString>
class QWidget;
// Offline, modal conversion workspace. Never changes or executes the source.
void showSqlConversion(QWidget *, quesail::sql::compiler::Dialect,
                       const QString &,
                       quesail::sql::compiler::NameResolutionContext = {},
                       quesail::MetadataSnapshotPtr = {},
                       quesail::sql::compiler::FormatStyle = {},
                       quesail::ui::ExportContext = {},
                       quesail::DatabaseKind sourceKind = quesail::DatabaseKind::Unknown,
                       quesail::sql::compiler::ServerVersionOptions sourceVersions = {});
