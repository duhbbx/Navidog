#pragma once

#include "quesail/mysql_accounts.hpp"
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
        std::function<std::optional<quesail::ConnectionProfile>()>;
    MySqlAccountsPane(const quesail::ConnectionProfile &, Authenticate);
    ~MySqlAccountsPane() override;

    void refresh();
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);

  private:
    using Completion = std::function<void()>;
    using Task = std::function<Completion(quesail::Database &,
                                          const quesail::ConnectionProfile &,
                                          const quesail::Cancellation &)>;
    quesail::DatabaseKind driver_;
    bool writable_, busy_ = false, loaded_ = false;
    Authenticate authenticate_;
    QThread thread_;
    QObject *worker_;
    quesail::Cancellation cancel_;
    quesail::MySqlAccountCatalog catalog_;
    quesail::MySqlAccountKey displayed_;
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
    void rebuildAccounts(const quesail::MySqlAccountKey &preferred,
                         bool chooseFirst = false);
    void installCatalog(quesail::MySqlAccountCatalog,
                        const quesail::MySqlAccountKey &preferred);
    const quesail::MySqlAccount *selected() const;
    void selectAccount(bool fetch = false);
    void setupScope();
    void loadTables();
    void renderActions();
    void editAccount(quesail::MySqlAccountAction);
    void editPrivileges(quesail::MySqlAccountAction);
    void confirmChange(quesail::MySqlAccountChange);
    quesail::MySqlPrivilegeTarget currentTarget() const;
    QStringList checkedPrivileges() const;
    void clearPrivilegeSelection();
};
