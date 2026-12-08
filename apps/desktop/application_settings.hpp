#pragma once
#include "quesail/sql_file_task.hpp"
#include "quesail/ai_profiles.hpp"
#include <QHash>
#include "workspace_tab_settings.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <QString>
#include <functional>
#include <memory>
class QWidget;
class AgentMcpRuntime;
enum class SshCursorStyle { Remote, Block, Bar, Underline };
struct DatabaseConsoleSettings {
  static constexpr int minFontSize = 8, maxFontSize = 24;
  static constexpr int maxInputLines = 10000, maxResultRows = 5000, maxRetainedLines = 20000;
  int inputFontSize = 12, outputFontSize = 12;
  int inputLines = 1000, resultRows = 100, retainedLines = 500;
};

struct ObjectNavigationSettings {
  bool showSystemObjects = true;
  bool showColumns = true;
  bool showCounts = true;
  bool showComments = false;
  bool prefetchCounts = true;
};

struct ApplicationSettings {
  QString editorFontFamily; // Empty uses the default SQL font.
  QString exportDirectory; // Empty follows the operating system download directory.


  bool restoreWorkspace = true, editorWordWrap = false, resultsBeside = false,
       autoMetadata = true, editorCompletion = true, automaticUpdateCheck = true;
  int completionMinPrefix = 1;
  int editorFontSize = 12, editorIndentWidth = 4, queryRowLimit = 1000;
  int queryStatementLimit = quesail::sql::defaultQueryStatements;
  int sqlFileStatementLimit = quesail::defaultSqlFileStatements;
  quesail::QuerySafetyPolicy querySafety;
  DatabaseConsoleSettings databaseConsole;
  ObjectNavigationSettings objectNavigation;
  WorkspaceTabSettings workspaceTabs;
  quesail::SshSessionOptions sshDefaults;
  SshCursorStyle sshCursorStyle = SshCursorStyle::Remote;
  bool sshCursorBlink = true;

  int optimizerAssumedRows = 10000, optimizerMemoryMiB = 64,
      optimizerTimeMs = 2000, optimizerGroups = 2048, optimizerMemoMiB = 64;

  double optimizerCpuWeight = 1, optimizerIoWeight = 100,
         optimizerMemoryWeight = 0;

  bool optimizerFilterPushdown = true, optimizerJoinCommute = true,
       optimizerJoinAssociate = true;

  bool optimizerHep = true;

  quesail::sql::compiler::FormatStyle formatting;
};

quesail::sql::optimizer::PlannerOptions

optimizationOptions(const ApplicationSettings &);

ApplicationSettings loadApplicationSettings(const QString &path);

void saveApplicationSettings(const QString &path, const ApplicationSettings &);

inline constexpr int aiSettingsCategory = 10;
inline constexpr int mcpSettingsCategory = 11;

class ApplicationSettingsEditor {
public:
    ApplicationSettingsEditor(QWidget *parent, const QString &path, const ApplicationSettings &initial,
                              QHash<QString, quesail::AiProfileSecrets> *secrets = nullptr,
                              AgentMcpRuntime *runtime = nullptr);
    ~ApplicationSettingsEditor();
    bool open(quesail::sql::compiler::Dialect dialect, std::function<QString()> sample, int category,
              const QVector<quesail::ConnectionProfile> &profiles, const QString &connection = {},
              const QString &database = {});
    const ApplicationSettings &settings() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};

bool editApplicationSettings(QWidget *, const QString &path,
                             quesail::sql::compiler::Dialect,
                             const QString &sample, int category = 0,
                             QHash<QString, quesail::AiProfileSecrets> *aiSessionSecrets = nullptr,
                             AgentMcpRuntime *mcpRuntime = nullptr,
                             const QVector<quesail::ConnectionProfile> &profiles = {},
                             const QString &mcpConnection = {}, const QString &mcpDatabase = {});
