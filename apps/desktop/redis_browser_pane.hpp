#pragma once

#include "workspace_pane.hpp"
#include "navidog/types.hpp"
#include <QHash>
#include <QSet>
#include <functional>

class QLabel;
class QTreeWidget;
class QTreeWidgetItem;
class ResultModel;
class QStackedWidget;
class QPlainTextEdit;
class QTableView;
class QTimer;
class RedisWorkspaceTools;
enum class RedisToolsPage;
namespace navidog { class QueryService; }
namespace navidog::ui { class Button; class CheckBox; class Select; class TextInput; }

class RedisBrowserPane final : public WorkspacePane {
public:
    using ResolveProfile = std::function<std::optional<navidog::ConnectionProfile>()>;
    RedisBrowserPane(const navidog::ConnectionProfile &, navidog::QueryService &, ResolveProfile,
                     std::function<void(QVector<QByteArray>)> openConsole, QWidget *parent);
    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &);
    void startScan();
    void openKey(const QByteArray&);
    void openTools(RedisToolsPage);
    void disconnect();

private:
    enum class Request { None, Scan, PrefixRefresh, Preview, ChangePreview, Apply, RowRemove, MemberApply };
    struct PrefixRefresh {
        QByteArray prefix, cursor = "0";
        QHash<QByteArray, QPair<QString, QVariant>> metadata;
        int remainingKeys = 0;
        qint64 remainingBytes = 0;
        int pages = 0;
    };
    void showMaintenance();
    void createKey();
    void configureGrouping();
    QVector<QByteArray> selectedKeys() const;
    void deleteRow(QTreeWidgetItem *);
    void finishRowRemoval(navidog::QueryResult);
    void showMemberMenu(const QPoint &);
    void submitMember(bool remove, QByteArray member, QByteArray score = {});
    void applyPreparedChange(const navidog::QueryResult &);
    void previewChange(navidog::RedisOperation, QVector<QByteArray>, QString rowScope = {});
    void confirmChange(const navidog::QueryResult &);
    void showChangeResult(navidog::QueryResult);
    bool run(navidog::QueryExecutionOptions, Request);
    void readPage();
    void searchPrefix(const QByteArray &);
    void refreshPrefix(const QByteArray &);
    void readPrefixPage();
    void finishPrefixPage(const navidog::QueryResult &);
    void clearDetails();
    void rebuildTree();
    QTreeWidgetItem* addKey(const QByteArray &);
    void showKeyMetadata(QTreeWidgetItem *, const QString &, const QVariant &);
    void showKey(QTreeWidgetItem *);
    bool readKey(navidog::RedisValuePage);
    bool readKeyFor(const QByteArray &, navidog::RedisValuePage);
    void showDetails(navidog::QueryResult);
    void renderValue();
    navidog::RedisValuePage memberPage() const;
    void updateControls();

    navidog::QueryService &service_;
    ResolveProfile resolveProfile_;
    const QString sessionId_;
    Request pending_ = Request::None;
    QByteArray pattern_, cursor_ = "0", groupSeparator_ = ":";
    navidog::RedisScanRequest scanOptions_;
    std::optional<PrefixRefresh> prefixRefresh_;
    QHash<QByteArray, QPair<QString, QVariant>> keyMetadata_;
    QVector<QByteArray> keys_;
    QSet<QByteArray> seen_;
    QHash<QByteArray, QTreeWidgetItem *> groups_;
    std::optional<QByteArray> selected_, requestedKey_, queuedKey_;
    navidog::RedisValuePage valuePage_, requestedPage_;
    QByteArray valueCursor_;
    QString selectedType_, targetTitle_;
    navidog::RedisOperationRequest change_;
    QString rowRemovalScope_;
    QVector<QByteArray> rowRemovalKeys_;
    bool preparedChange_ = false;
    std::optional<qint64> totalKeys_;
    bool readOnly_ = false;
    qint64 keyBytes_ = 0;
    int emptyPages_ = 0;
    quint64 previewGeneration_ = 0;
    bool scanned_ = false, oversized_ = false, limited_ = false;
    navidog::ui::TextInput *patternInput_;
    navidog::ui::CheckBox *treeMode_, *fuzzy_, *persistentOnly_, *wrapValue_;
    navidog::ui::Select *scope_, *keyType_, *decoding_, *valueFormat_;
    navidog::ui::Button *scan_, *next_, *stop_, *json_, *groupsButton_, *nextValue_, *maintenance_, *newKey_, *memberAdd_;
    QWidget *scoreFilters_, *valueTools_, *memberTools_, *detailActions_, *memberEntry_;
    navidog::ui::TextInput *minimumScore_, *maximumScore_;
    navidog::ui::TextInput *memberSearch_, *scoreEntry_, *memberEntryValue_;
    navidog::ui::CheckBox *descending_;
    QLabel *status_, *keyInfo_, *keyFacts_, *detailStatus_, *memberCount_;
    QTreeWidget *tree_;
    ResultModel *model_;
    QTableView *table_;
    QTimer *autoRefresh_;
    QPlainTextEdit *formatted_;
    QStackedWidget *details_;
    RedisWorkspaceTools *workspaceTools_;
};
