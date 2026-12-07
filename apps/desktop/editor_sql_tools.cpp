#include "editor_sql_tools.hpp"
#include "quesail/database_sql.hpp"
#include "editor.hpp"
#include "metadata_controller.hpp"
#include "sql_conversion.hpp"
#include "sql_optimization.hpp"

#include <algorithm>
#include <utility>

EditorSqlTools::EditorSqlTools(const QVector<quesail::ConnectionProfile> &profiles,
                               const MetadataController &metadata,
                               const ApplicationSettings &settings, QString storePath)
    : profiles_(profiles), metadata_(metadata), settings_(settings), storePath_(std::move(storePath)) {}

void EditorSqlTools::open(QWidget &pane, const SqlEditor &editor, EditorSqlTool tool,
                          const QString &profileId, const QString &database,
                          const QString &schema) const {
    namespace sql = quesail::sql::compiler;
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
        [&](const auto &profile) { return profile.id == profileId; });
    sql::NameResolutionContext context;
    context.dialect = sql::Dialect::SQLite;
    context.database = database.toStdString();
    context.schema = schema.toStdString();
    quesail::MetadataSnapshotPtr snapshot;
    quesail::ui::ExportContext output;
    QString statisticsKey;
    if (found != profiles_.cend()) {
        context.dialect = quesail::compilerDialectFor(found->driver)
                              .value_or(sql::Dialect::SQLite);
        const auto effectiveDatabase = database.isEmpty() ||
                                       found->driver == quesail::DatabaseKind::SQLite ||
                                       quesail::usesOracleSql(found->driver)
                                           ? found->database : database;
        context.database = effectiveDatabase.toStdString();
        snapshot = metadata_.snapshot(*found, effectiveDatabase, schema);
        output = quesail::ui::exportContext(*found, database, schema);
        if (tool == EditorSqlTool::Optimize)
            statisticsKey = "optimizer.statistics." + quesail::metadataKey(*found, effectiveDatabase, schema);
    }
    const auto sqlText = editor.selectedSqlOrAll();
    const auto kind = found == profiles_.cend() ? quesail::DatabaseKind::Unknown : found->driver;
    const auto versions = editor.serverVersions();
    if (tool == EditorSqlTool::Convert)
        showSqlConversion(&pane, context.dialect, sqlText, context, snapshot, settings_.formatting,
                          output, kind, versions);
    else
        showSqlOptimization(&pane, context.dialect, sqlText, context, snapshot, storePath_,
                            statisticsKey, settings_, output, kind, versions);
}
