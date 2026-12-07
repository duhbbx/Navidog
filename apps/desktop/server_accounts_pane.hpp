#pragma once

#include "workspace_pane.hpp"
#include "quesail/server_accounts.hpp"
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QStandardItemModel;
class QSpinBox;
class QToolButton;
class QTreeView;

class ServerAccountsPane final : public WorkspacePane {
    Q_OBJECT
public:
    using ProfileProvider = std::function<std::optional<quesail::ConnectionProfile>()>;
    ServerAccountsPane(const quesail::ConnectionProfile &, const QString &database, ProfileProvider);
    ~ServerAccountsPane() override;
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);
    void refresh();

private:
    using Profile = quesail::ConnectionProfile;
    using Catalog = quesail::ServerAccountCatalog;
    using Details = quesail::ServerAccountDetails;
    using Principal = quesail::ServerPrincipal;
    using Change = quesail::ServerAccountChange;
    struct Result {
        QString error, notice, issuedCredential;
        std::optional<Catalog> catalog;
        std::optional<Details> details;
        QStringList choices;
        quesail::AccountTablespaces tablespaces;
    };
    using Read = std::function<Result(quesail::Database &, const Profile &, const quesail::Cancellation &)>;
    using Done = std::function<void(const Result &)>;

    void dispatch(Read, Done);
    void setRealm(quesail::AccountRealm, bool refresh);
    void installCatalog(const Catalog &, const QString &preferred = {});
    void rebuild(const QString &preferred = {});
    void selectPrincipal(bool read = true);
    const Principal *selected() const;
    void updateActions();
    void updateScope();
    void scopeChanged();
    void loadObjects();
    void principalAction(quesail::AccountAction, quesail::PrincipalKind = quesail::PrincipalKind::User);
    void permissionAction(quesail::AccountAction);
    void confirm(Change);

    Profile previewProfile_;
    ProfileProvider authenticate_;
    quesail::AccountEngine engine_;
    quesail::AccountRealm realm_ = quesail::AccountRealm::Database;
    Catalog catalog_;
    quesail::Cancellation cancel_;
    bool busy_ = false, loaded_ = false, writable_ = false;
    bool genericJdbc_ = false;
    QStringList ignite2Known_;
    bool updating_ = false;
    QString displayedKey_, objectDirectory_;
    QLineEdit *filter_{};
    QComboBox *type_{}, *realmChoice_{}, *scope_{}, *role_{}, *privilege_{}, *schema_{}, *object_{};
    QLineEdit *qualifier_{};
    QTreeView *view_{};
    QStandardItemModel *model_{};
    QPlainTextEdit *permissions_{};
    QLabel *status_{}, *summary_{}, *detailStatus_{}, *connectionLabel_{}, *description_{};
    QCheckBox *option_{}, *managementTls_{};
    QSpinBox *managementPort_{};
    QWidget *editor_{};
    QToolButton *refresh_{}, *newUser_{}, *newRole_{}, *external_{};
    QToolButton *rename_{}, *password_{}, *drop_{}, *enable_{}, *disable_{};
    QToolButton *grant_{}, *revoke_{}, *deny_{};
};
