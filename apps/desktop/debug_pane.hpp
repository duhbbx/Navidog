#pragma once
#include "navidog/debugger.hpp"
#include <QJsonObject>
#include <QWidget>
class SqlEditor;
class DebugController;
class QTabWidget;
class QTreeView;
class QStandardItemModel;
class QStandardItem;
class QToolButton;
class QLineEdit;
class QPlainTextEdit;
class QLabel;
class QSplitter;
class QComboBox;
class QCheckBox;
class QSpinBox;
class DebugPane final : public QWidget {
    Q_OBJECT
  public:
    explicit DebugPane(SqlEditor *source, QWidget *parent = nullptr);
    void setContext(const navidog::ConnectionProfile &,
                    const navidog::SourceDefinition &);
    void activate(const navidog::ConnectionProfile &,
                  const navidog::SourceDefinition &);
    bool active() const;
    void stop();
    void showAssistance();
    void activateMySqlTestCopy(navidog::ConnectionProfile);
    QJsonObject sessionState() const;
    void restoreState(const QJsonObject &);
    void showGuide();

  protected:
    void showEvent(QShowEvent *) override;

  public:
  signals:
    void queryRequested(const QString &);
    void sourceInsertionRequested(const QString &);
    void changed();
    void activityChanged();
    void notice(const QString &);
    void activated();
    void mysqlTestCopyRequested();
    void traceCallRequested();

  private:
    SqlEditor *source_, *code_;
    DebugController *controller_;
    navidog::ConnectionProfile profile_;
    std::optional<navidog::ConnectionProfile> mysqlTestProfile_;
    navidog::SourceDefinition definition_;
    navidog::DebugCapabilities capabilities_;
    navidog::DebugStart start_;
    navidog::DebugSnapshot snapshot_;
    QVector<navidog::DebugBreakpoint> breakpoints_;
    QStringList watches_;
    QString runId_;
    bool suppressAssistance_ = false, guideSeen_ = false, updating_ = false;
    int frame_ = 0;
    QSplitter *splitter_;
    QTabWidget *panels_;
    QToolButton *startButton_, *into_, *over_, *out_, *stop_, *check_,
        *collapse_, *mysqlCopyButton_;
    QToolButton *outputButton_, *logButton_, *createLogButton_, *selectionButton_;
    QToolButton *splStartButton_, *splStopButton_, *splCallButton_, *splOpenButton_;
    QLabel *status_, *inlineError_, *capability_;
    QStandardItemModel *variables_, *parameters_, *watchModel_, *stack_,
        *bpModel_, *checks_, *trace_;
    QTreeView *watchView_, *stackView_, *bpView_;
    QPlainTextEdit *output_;
    QPlainTextEdit *splTraceOutput_;
    QLineEdit *traceFilter_;
    QComboBox *keymap_;
    void inspect();
    void start();
    void startMySqlTestCopy();
    bool supportsMySqlTestCopy() const;
    void applySnapshot(const navidog::DebugSnapshot &);
    void updateControls();
    void renderBreakpoints();
    void toggleBreakpoint(int, bool disable = false);
    void editBreakpoint(int);
    void sync();
    void insertOutput(bool log);
    void createLogTable();
    void loadTrace();
    void insertSplTraceStart();
    void insertSplTraceSql(const QString &);
    void openSplTrace();
    void openCallQuery();
    void executePreview(const QString &, const QString &);
    void addWatch();
    QString sourceKey() const;
    QString traceSchema() const;
    QString sourceRoutine() const;
    QString sourceSchema() const;
    void updateKeymap();
    void appendOutput(const QString &);
};
