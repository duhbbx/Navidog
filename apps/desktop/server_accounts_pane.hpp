#pragma once

#include "workspace_pane.hpp"
#include "navidog/server_accounts.hpp"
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
    using ProfileProvider = std::function<std::optional<navidog::ConnectionProfile>()>;
    ServerAccountsPane(const navidog::ConnectionProfile &, const QString &database, ProfileProvider);
    ~ServerAccountsPane() override;
    QJsonObject sessionState() const override;
    void restoreState(const QJsonObject &);
    void refresh();

private:
    using Profile = navidog::ConnectionProfile;
    using Catalog = navidog::ServerAccountCatalog;
    using Details = navidog::ServerAccountDetails;
    using Principal = navidog::ServerPrincipal;
    using Change = navidog::ServerAccountChange;
    struct Result {
        QString error, notice, issuedCredential;
        std::optional<Catalog> catalog;
        std::optional<Details> details;
        QStringList choices;
        navidog::AccountTablespaces tablespaces;
    };
    using Read = std::function<Result(navidog::Database &, const Profile &, const navidog::Cancellation &)>;
    using Done = std::function<void(const Result &)>;

    void dispatch(Read, Done);
    void setRealm(navidog::AccountRealm, bool refresh);
    void installCatalog(const Catalog &, const QString &preferred = {});
    void rebuild(const QString &preferred = {});
    void selectPrincipal(bool read = true);
    const Principal *selected() const;
    void updateActions();
    void updateScope();
    void scopeChanged();
    void loadObjects();
    void principalAction(navidog::AccountAction, navidog::PrincipalKind = navidog::PrincipalKind::User);
    void permissionAction(navidog::AccountAction);
    void confirm(Change);

    Profile previewProfile_;
    ProfileProvider authenticate_;
    navidog::AccountEngine engine_;
    navidog::AccountRealm realm_ = navidog::AccountRealm::Database;
    Catalog catalog_;
    navidog::Cancellation cancel_;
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
