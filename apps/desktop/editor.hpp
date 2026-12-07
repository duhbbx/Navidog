#pragma once
#include "sql_text_view.hpp"
#include <QHash>
#include <QMap>
#include <QPointer>
#include <QTextBlock>
#include "navidog/sql/compiler/formatter.hpp"
#include "editor_diagnostics.hpp"
#include "editor_completion.hpp"
#include <optional>
// Appearance follows the nearest settings scope, including windows and dialogs.
QFont sqlTextFont(const QString &family = {}, int size = 12);
void setSqlTextAppearance(QWidget &, const QString &family, int size, int indent);
void installSqlTextAppearance(QWidget &);
void refreshSqlTextAppearances(QWidget &);
void appendSqlToLog(QPlainTextEdit &, const QString &, navidog::DatabaseKind, const QString &prefix = {},
                    const std::shared_ptr<const QString> &copyText = {});
void appendColoredLogText(QPlainTextEdit &, const QString &, const QColor &,
                          const std::shared_ptr<const QString> &copyText = {});
class QTextEdit;
void appendPlainLogText(QTextEdit &, const QString &);
void appendSqlToLog(QTextEdit &, const QString &, navidog::DatabaseKind,
                    const std::shared_ptr<const QString> &copyText = {});
void appendColoredLogText(QTextEdit &, const QString &, const QColor &,
                          const std::shared_ptr<const QString> &copyText = {});
QString logCopyTextAt(const QTextBlock &);

class QContextMenuEvent;
class QDialog;
class QLineEdit;
class QCheckBox;
class QLabel;
class QHideEvent;
class QTreeView;
namespace navidog::ui { class DiagnosticCard; }

class SqlHighlighter;
class SqlReadOnlyView final : public SqlTextView {
    Q_OBJECT
public:
    explicit SqlReadOnlyView(QWidget* parent=nullptr);
    void setDialect(navidog::sql::compiler::Dialect);
    void setDatabaseKind(navidog::DatabaseKind);
    void setFormatStyle(const navidog::sql::compiler::FormatStyle &);
    void setSourceSql(const QString &);
    void setFormattingEnabled(bool enabled);
    QWidget *withActions(bool showCopy = true);
    void formatSql();
    void copySql();
signals:
    void formatStatusChanged(const QString &);
    void formatAvailabilityChanged();
protected:
    void contextMenuEvent(QContextMenuEvent *) override;
private:
    bool canFormat() const;
    SqlHighlighter* highlighter_;
    navidog::sql::compiler::Dialect dialect_ = navidog::sql::compiler::Dialect::PostgreSQL;
    navidog::sql::compiler::SqlExtension extension_ = navidog::sql::compiler::SqlExtension::None;
    std::optional<navidog::sql::compiler::FormatStyle> formatStyle_;
    QString sourceSql_;
    quint64 formatContext_ = 0;
    bool formattingEnabled_ = true, formatting_ = false;
};

class SqlEditor : public SqlTextView {
    mutable QString snapshotText_;
    mutable int snapshotRevision_ = -1;
    mutable const QTextDocument *snapshotDocument_ = nullptr;
    Q_OBJECT
public:
    explicit SqlEditor(QWidget* parent = nullptr, QWidget* completionHost = nullptr);
    ~SqlEditor() override;
    QString selectedSqlOrAll() const;
    static constexpr int largeTextThreshold = 1024 * 1024;
    static constexpr int largeLineCount = 50000;
    static constexpr int highlightedLinePrefix = 8192;
    static constexpr int sqlSelectionLimit = 256 * 1024;
    bool largeDocument() const { return largeDocument_; }
    bool hasBoundedSqlSelection() const;
    QString textSnapshot() const;
    void installLargeDocument(QTextDocument *source);
    void setPlainText(const QString &text);

    void applyPreferences(int fontSize,int indentWidth,bool wordWrap,bool completion=true,int completionPrefix=1);
    navidog::DatabaseKind databaseKind() const { return diagnosticKind_; }
    void setSnippetCompletions(QVector<QPair<QString,QString>> items) { completionController_->setSnippets(std::move(items)); }
    void setSqlToolsEnabled(bool conversion,bool optimization){conversionEnabled_=conversion;optimizationEnabled_=optimization;}
    void setDebugGutterEnabled(bool);
    void setDebugBreakpoints(const QMap<int,QPair<bool,QString>>&);
    void setDebugExecutionLine(int,const QString& error={});
    void setDebugAssistanceEnabled(bool enabled, bool splTrace = false, bool jdbcTrace = false){
        debugAssistance_=enabled;
        splTraceAssistance_=splTrace;
        jdbcTraceAssistance_=jdbcTrace;
    }
    int debugLineAt(int y)const;

    void showFind(bool replace=false);
    void showCompletion(){if(!isReadOnly() && !largeDocument_){setFocus();completionController_->request(SqlCompletionController::Activation::Manual);}}
    bool findNext(bool backward=false);
    void replaceCurrent();
    void replaceAll();
    void indentLines(bool remove=false);
    void toggleLineComment();
    void goToLine();
    void setHighlightDialect(navidog::sql::compiler::Dialect);
    navidog::sql::compiler::Dialect highlightDialect() const { return highlightDialect_; }
    void setDatabaseContext(const navidog::ConnectionProfile&, const QString& database,
                            const QString& schema = {});
    void setDiagnosticContext(navidog::DatabaseKind, const QString& database={}, const QString& schema={},
                              bool calciteExtensions=false, navidog::sql::compiler::ServerVersionOptions versions = {});
    void setMetadataSyncState(const QString&);
    void setRedisKeys(QVector<QByteArray>);
    void setMetadataSnapshot(navidog::MetadataSnapshotPtr,
                             QVector<navidog::MetadataSnapshotPtr> related = {});
    void setQuerySafetyPolicy(const navidog::QuerySafetyPolicy&);
    void setLiveSafetyMarks(QVector<SqlEditorDiagnostic>);
    const QVector<SqlEditorDiagnostic>& diagnostics() const { return diagnostics_; }
    QString diagnosticAtPosition(int position) const;
    QString diagnosticStatus() const { return diagnosticStatus_; }
    navidog::sql::compiler::SqlExtension sqlExtension() const { return extension_; }
    navidog::sql::compiler::ServerVersionOptions serverVersions() const;
signals:
    void largeDocumentChanged(bool);
    void highlightDialectChanged();
    void sourceDocumentReplaced();
    void diagnosticsChanged();
    void diagnosticStatusChanged(const QString&);
    void conversionRequested();
    void saveSnippetRequested();
    void insertSnippetRequested();
    void optimizationRequested();
    void debugBreakpointRequested(int line,bool disable);
    void debugWatchRequested();
    void debugAssistRequested(int action);

protected:
    bool eventFilter(QObject*,QEvent*) override;
    void paintEvent(QPaintEvent*) override;
    bool viewportEvent(QEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void hideEvent(QHideEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void inputMethodEvent(QInputMethodEvent*) override;
    bool handleCompletionKey(QKeyEvent*);
    int markerWidth() const override { return debugGutter_ ? 20 : 4; }
    QColor paintLineMarker(QPainter &, const QTextBlock &, int) override;
    void markerClicked(const QTextBlock &, Qt::KeyboardModifiers) override;
    QString markerTooltip(const QTextBlock &) const override;
    void contextMenuEvent(QContextMenuEvent*) override;
private:
    bool debugGutter_=false,debugAssistance_=false,splTraceAssistance_=false,jdbcTraceAssistance_=false;
    int debugLine_=0;
    QString debugError_;
    QMap<int,QPair<bool,QString>> debugBreakpoints_;
    SqlHighlighter* highlighter_;
    void enableLargeDocument();
    void checkDocumentSize(int position);
    void observeDocument();
    void highlightVisibleSql();
    struct HighlightedBlock {
        QTextBlock block;
        bool commentBefore;
        bool commentAfter;
    };
    QHash<int, HighlightedBlock> highlightedBlocks_;
    bool largeDocument_ = false;
    bool highlightInvalidated_ = true;
    navidog::sql::compiler::Dialect highlightDialect_ = navidog::sql::compiler::Dialect::PostgreSQL;
    int indentWidth_=4;
    bool completionEnabled_=true;
    int completionPrefix_=1;
    bool conversionEnabled_=false,optimizationEnabled_=false;
    SqlDiagnosticController* diagnosticController_;
    QVector<SqlEditorDiagnostic> diagnostics_, localDiagnostics_, liveSafetyMarks_;
    void refreshDiagnostics();
    QString diagnosticStatus_;
    navidog::sql::compiler::ServerVersionOptions serverVersions_;
    navidog::DatabaseKind diagnosticKind_ = navidog::DatabaseKind::Unknown;
    QString diagnosticDatabase_;
    navidog::MetadataSnapshotPtr compilerMetadata_;
    navidog::sql::compiler::SqlExtension extension_ = navidog::sql::compiler::SqlExtension::None;
    void updateEditorSelections();
    void scheduleEditorSelections();
    void requestCompletionForText(const QString&);
    bool selectionUpdatePending_=false;
    navidog::ui::DiagnosticCard* diagnosticCard_;
    QPointer<QTreeView> completionList_;
    SqlCompletionController* completionController_;
    int completionRevision_=0;
    void acceptCompletion(const QModelIndex&);
    void showCompletionList();
    void dismissCompletion();
    QDialog* findDialog_=nullptr;
    QLineEdit *findText_=nullptr,*replaceText_=nullptr;
    QCheckBox *findCase_=nullptr,*findWord_=nullptr;
    QLabel* findStatus_=nullptr;
    QWidget* replaceRow_=nullptr;
    void transformLines(int operation);
};
