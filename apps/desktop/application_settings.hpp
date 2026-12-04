#pragma once
#include "workspace_tab_settings.hpp"
#include "navidog/query_safety.hpp"
#include "navidog/connection_options.hpp"
#include "navidog/sql/compiler/formatter.hpp"
#include "navidog/sql/optimizer/optimizer.hpp"
#include <QString>
class QWidget;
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
  navidog::QuerySafetyPolicy querySafety;
  DatabaseConsoleSettings databaseConsole;
  ObjectNavigationSettings objectNavigation;
  WorkspaceTabSettings workspaceTabs;
  navidog::SshSessionOptions sshDefaults;
  SshCursorStyle sshCursorStyle = SshCursorStyle::Remote;
  bool sshCursorBlink = true;

  int optimizerAssumedRows = 10000, optimizerMemoryMiB = 64,
      optimizerTimeMs = 2000, optimizerGroups = 2048, optimizerMemoMiB = 64;

  double optimizerCpuWeight = 1, optimizerIoWeight = 100,
         optimizerMemoryWeight = 0;

  bool optimizerFilterPushdown = true, optimizerJoinCommute = true,
       optimizerJoinAssociate = true;

  bool optimizerHep = true;

  navidog::sql::compiler::FormatStyle formatting;
};

navidog::sql::optimizer::PlannerOptions

optimizationOptions(const ApplicationSettings &);

ApplicationSettings loadApplicationSettings(const QString &path);

void saveApplicationSettings(const QString &path, const ApplicationSettings &);

bool editApplicationSettings(QWidget *, const QString &path,
                             navidog::sql::compiler::Dialect,
                             const QString &sample, int category = 0);
