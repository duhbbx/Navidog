#pragma once

#include "navidog/mysql_accounts.hpp"
#include "workspace_pane.hpp"
#include <QThread>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QStandardItemModel;
class QToolButton;
class QTreeView;

class MySqlAccountsPane final : public WorkspacePane {
    Q_OBJECT
  public:
    using Authenticate =
        std::function<std::optional<navidog::ConnectionProfile>()>;
    MySqlAccountsPane(const navidog::ConnectionProfile &, Authenticate);
    ~MySqlAccountsPane() override;

    void refresh();
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

  private:
    using Completion = std::function<void()>;
    using Task = std::function<Completion(navidog::Database &,
                                          const navidog::ConnectionProfile &,
                                          const navidog::Cancellation &)>;
    navidog::DatabaseKind driver_;
    bool writable_, busy_ = false, loaded_ = false;
    Authenticate authenticate_;
    QThread thread_;
    QObject *worker_;
    navidog::Cancellation cancel_;
    navidog::MySqlAccountCatalog catalog_;
    navidog::MySqlAccountKey displayed_;
    QLineEdit *accountFilter_;
    QComboBox *stateFilter_, *scope_, *database_, *table_;
    QTreeView *accountsView_, *privilegesView_;
    QStandardItemModel *accounts_, *privileges_;
    QLabel *accountHeading_, *accountFacts_, *status_, *accountCount_, *target_;
    QPlainTextEdit *grants_;
    QToolButton *refresh_, *create_, *rename_, *password_, *lock_, *unlock_,
        *drop_, *grant_, *revoke_;
    QCheckBox *grantOption_;

    void schedule(Task);
    void rebuildAccounts(const navidog::MySqlAccountKey &preferred,
                         bool chooseFirst = false);
    void installCatalog(navidog::MySqlAccountCatalog,
                        const navidog::MySqlAccountKey &preferred);
    const navidog::MySqlAccount *selected() const;
    void selectAccount(bool fetch = false);
    void setupScope();
    void loadTables();
    void renderActions();
    void editAccount(navidog::MySqlAccountAction);
    void editPrivileges(navidog::MySqlAccountAction);
    void confirmChange(navidog::MySqlAccountChange);
    navidog::MySqlPrivilegeTarget currentTarget() const;
    QStringList checkedPrivileges() const;
    void clearPrivilegeSelection();
};
